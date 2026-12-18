#include "Slic3r/Biz/FitToBed.hpp"

#include "Slic3r/Biz/Algorithms/ModelObject.hpp"
#include "Slic3r/Biz/ArrangeInteractor.hpp"
#include "Slic3r/Biz/I18N.hpp"
#include "Slic3r/Biz/IMessageDialogProvider.hpp"
#include "Slic3r/Biz/IUndoProvider.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Biz/Scene/SceneInteractor.hpp"
#include "Slic3r/Biz/Scene/Selection.hpp"
#include "Slic3r/Domain/Bed.hpp"
#include "Slic3r/Domain/BedInstance.hpp"
#include "Slic3r/Domain/ConfigContainer.hpp"
#include "Slic3r/Domain/ModelInstance.hpp"
#include "Slic3r/Domain/ModelObject.hpp"
#include "Slic3r/Domain/Project.hpp"
#include "Slic3r/Log.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace Slic3r::Biz::FitToBed {

namespace {

bool fits(const Domain::Vec3d& size, const BedGeometry& bed)
{
    constexpr double tolerance = 1e-3;
    return size.x() <= bed.size.x() + tolerance && size.y() <= bed.size.y() + tolerance
        && (bed.max_height <= 0. || size.z() <= bed.max_height + tolerance);
}

std::string size_text(const Domain::Vec3d& size)
{
    return fmt::format("{:.0f} × {:.0f} × {:.0f} mm", size.x(), size.y(), size.z());
}

} // namespace

std::optional<Fit> oversize_fit(const Domain::Vec3d& size, const BedGeometry& bed)
{
    if ((size.array() <= 0.).any() || (bed.size.array() <= 0.).any() || fits(size, bed)) {
        return std::nullopt;
    }
    // A file in meters read as millimeters, or written by an application which mixes them up.
    const Domain::Vec3d in_mm = size / 1000.;
    if (fits(in_mm, bed) && in_mm.maxCoeff() >= 2.) {
        return Fit{0.001, true};
    }
    double factor = std::min(bed.size.x() / size.x(), bed.size.y() / size.y());
    if (bed.max_height > 0.) {
        factor = std::min(factor, bed.max_height / size.z());
    }
    return Fit{0.95 * factor, false};
}

std::optional<BedGeometry> bed_geometry(const Domain::Project& project, const Domain::BedRef& bed)
{
    const Domain::ConfigContainer* config_container =
        project.find_config_container(bed.config_container_id);
    const Domain::BedInstance* bed_instance = project.find_bed_instance_by_id(bed.instance_id);
    if (config_container == nullptr || bed_instance == nullptr) {
        return std::nullopt;
    }
    const Domain::Bed& shape = config_container->bed();
    const Domain::Vec3d offset = bed_instance->transformation.get_offset();
    return BedGeometry{
        shape.center() + Domain::Vec2d{offset.x(), offset.y()},
        shape.contour_aabb_extent(),
        static_cast<double>(shape.max_print_height())
    };
}

Domain::BoundingBox3d instance_box(const Domain::ModelInstance& instance)
{
    return Algorithms::ModelObject::instance_bounding_box(*instance.get_object(), instance);
}

Domain::Transform3d placed_matrix(
    const Domain::Transform3d& matrix,
    const Domain::BoundingBox3d& box,
    double factor,
    const Domain::Vec2d& target
)
{
    const Domain::Vec3d bottom{
        (box.min.x() + box.max.x()) / 2.,
        (box.min.y() + box.max.y()) / 2.,
        box.min.z()
    };
    Domain::Transform3d placed = Domain::Transform3d::Identity();
    placed.translate(Domain::Vec3d{target.x(), target.y(), 0.});
    placed.scale(factor);
    placed.translate(-bottom);
    return placed * matrix;
}

Domain::ElementRefs selected_instances(ProjectInteractor& project_interactor)
{
    const Scene::ObjectSelection& selection =
        project_interactor.scene_interactor().object_selection();
    const Domain::Project& project = project_interactor.selected_project();
    Domain::ElementRefs refs;
    std::set<std::pair<size_t, size_t>> added;
    auto add = [&](size_t object_id, size_t instance_id)
    {
        if (added.emplace(object_id, instance_id).second) {
            refs.emplace_back(object_id, instance_id);
        }
    };
    for (const Domain::ElementRef& element : selection.elements) {
        if (element.has_instance() && !element.has_volume()) {
            add(element.object_id, element.instance_id);
            continue;
        }
        const Domain::ModelObject* object = project.find_object_by_id(element.object_id);
        if (object == nullptr) {
            continue;
        }
        for (const Domain::ModelInstance* instance : object->instances) {
            add(element.object_id, instance->id().id);
        }
    }
    return refs;
}

void move_instances_to_bed(
    ProjectInteractor& project_interactor,
    const Domain::ElementRefs& instances,
    const Domain::BedRef& bed,
    IMessageDialogProvider* dialog_provider,
    UndoSnapshotType snapshot_type,
    bool fit_without_asking
)
{
    Domain::Project& project = project_interactor.selected_project();
    const std::optional<BedGeometry> geometry = bed_geometry(project, bed);
    if (!geometry || instances.empty()) {
        return;
    }

    Scene::SceneInteractor::ElementTransforms transforms;
    Domain::ElementRefs moved;
    for (const Domain::ElementRef& ref : instances) {
        const Domain::ModelInstance* instance =
            project.find_instance_by_id(ref.object_id, ref.instance_id);
        if (instance == nullptr) {
            continue;
        }
        const Domain::BoundingBox3d box = instance_box(*instance);
        const Domain::Vec3d size        = box.max - box.min;
        double factor                   = 1.;
        const std::optional<Fit> fit = oversize_fit(size, *geometry);
        if (fit.has_value() && fit_without_asking) {
            factor = fit->factor;
        } else if (fit.has_value() && dialog_provider != nullptr) {
            const std::string& name = instance->get_object()->name;
            const std::string text  = fit->from_meters ?
                fmt::format(
                    fmt::runtime(_u8L(
                        // TRN ColorSlicer. {0} is an object, {1} and {2} sizes like
                        // "79240 × 153788 × 61137 mm".
                        "\"{0}\" measures {1}, 1000 times more than it should: its file is "
                        "probably in meters.\n\nMake it 1000 times smaller ({2})?"
                    )),
                    name,
                    size_text(size),
                    size_text(size * fit->factor)
                ) :
                fmt::format(
                    fmt::runtime(_u8L(
                        // TRN ColorSlicer. {0} is an object, {1} and {3} sizes like
                        // "300 × 250 × 80 mm", {2} a percentage.
                        "\"{0}\" ({1}) is larger than the bed.\n\nScale it to {2:.0f} % ({3}) "
                        "so it fits?"
                    )),
                    name,
                    size_text(size),
                    fit->factor * 100.,
                    size_text(size * fit->factor)
                );
            bool scale = false;
            // TRN ColorSlicer: title of the question to scale down an object larger than the bed.
            dialog_provider->show_yesno_dialog(
                _u8L("The object does not fit the bed"),
                text,
                [&scale](bool answer) { scale = answer; }
            );
            if (scale) {
                factor = fit->factor;
            }
        }
        transforms.emplace(
            Domain::ElementRef{ref.object_id, ref.instance_id},
            placed_matrix(instance->get_matrix(), box, factor, geometry->center).matrix()
        );
        moved.emplace_back(ref.object_id, ref.instance_id);
        SPDLOG_INFO(
            "Move to bed: object \"{}\" {} scaled by {}",
            instance->get_object()->name,
            size_text(size),
            factor
        );
    }
    if (moved.empty()) {
        return;
    }

    project_interactor.scene_interactor().set_element_transforms(transforms);
    // Arranged with the objects already on the bed; one undo snapshot at the end.
    project_interactor.arrange_interactor().arrange_added_instances(
        project_interactor.selected_project_id(),
        moved,
        bed,
        snapshot_type
    );
}

Domain::ElementRefs instances_when_none_on_bed(
    ProjectInteractor& project_interactor,
    Domain::SelectionId project_id
)
{
    const Domain::Project* project = project_interactor.workbench().find_project_by_id(project_id);
    if (project == nullptr) {
        return {};
    }
    const Domain::ModelInstanceList& unplaced =
        project_interactor.scene_interactor().unplaced_model_instances(project_id);
    size_t instance_count = 0;
    for (const Domain::ModelObject* object : project->model().objects) {
        instance_count += object->instances.size();
    }
    if (unplaced.empty() || unplaced.size() != instance_count) {
        return {};
    }
    Domain::ElementRefs refs;
    for (const Domain::ModelInstance* instance : unplaced) {
        refs.emplace_back(instance->get_object()->id().id, instance->id().id);
    }
    return refs;
}

void put_loaded_instances_on_beds(
    ProjectInteractor& project_interactor,
    Domain::SelectionId project_id,
    const std::vector<std::pair<Domain::ElementRef, Domain::BedRef>>& bed_of_instance,
    const Domain::BedRef& default_bed,
    bool always,
    IMessageDialogProvider* dialog_provider
)
{
    if (project_interactor.selected_project_id() != project_id) {
        return;
    }
    const Domain::ModelInstanceList& unplaced =
        project_interactor.scene_interactor().unplaced_model_instances(project_id);
    if (unplaced.empty()
        || (!always && instances_when_none_on_bed(project_interactor, project_id).empty()))
    {
        return;
    }
    std::vector<std::pair<Domain::BedRef, Domain::ElementRefs>> groups;
    for (const Domain::ModelInstance* instance : unplaced) {
        const Domain::ElementRef ref{instance->get_object()->id().id, instance->id().id};
        Domain::BedRef bed = default_bed;
        for (const auto& [placed, plate_bed] : bed_of_instance) {
            if (placed.object_id == ref.object_id && placed.instance_id == ref.instance_id) {
                bed = plate_bed;
                break;
            }
        }
        auto group = std::ranges::find_if(groups, [&](const auto& g) { return g.first == bed; });
        if (group == groups.end()) {
            groups.emplace_back(bed, Domain::ElementRefs{});
            group = std::prev(groups.end());
        }
        group->second.push_back(ref);
    }
    SPDLOG_INFO("Loaded project: {} instances on no bed, put on {} beds", unplaced.size(), groups.size());
    for (const auto& [bed, refs] : groups) {
        move_instances_to_bed(project_interactor, refs, bed, dialog_provider);
    }
}

std::vector<std::pair<std::string, Domain::BedRef>> bed_choices(const Domain::Project& project)
{
    std::vector<std::pair<std::string, Domain::BedRef>> choices;
    const bool many_printers = project.config_containers().size() > 1;
    for (const auto& config_container : project.config_containers()) {
        for (const auto& bed_instance : config_container->bed_instances()) {
            std::string name = bed_instance->name();
            if (name.empty()) {
                // TRN ColorSlicer: a bed of the project, {} is its number.
                name = fmt::format(fmt::runtime(_u8L("Bed {}")), bed_instance->index() + 1);
            }
            if (many_printers) {
                name += " - " + config_container->selected_preset().hw_config.name;
            }
            choices.emplace_back(
                name,
                Domain::BedRef{config_container->id().id, bed_instance->id().id}
            );
        }
    }
    return choices;
}

} // namespace Slic3r::Biz::FitToBed
