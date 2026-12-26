#include "Slic3r/Biz/ProjectFileColors.hpp"
#include "Slic3r/Biz/FileLoadingLogic.hpp"
#include "Slic3r/Biz/Format/STL.hpp"
#include "Slic3r/Biz/Format/SVG.hpp"
#include "Slic3r/Biz/Format/OBJ.hpp"
#include "Slic3r/Biz/Format/ObjColors.hpp"
#include "Slic3r/Biz/Format/STEP.hpp"
#include "Slic3r/Biz/Format/3mf.hpp"
#include "Slic3r/Biz/Config/3mf_legacy.hpp"
#include "Slic3r/Biz/Scene/SceneInteractor.hpp"
#include "Slic3r/Biz/Algorithms/TriangleMesh.hpp"
#include "Slic3r/Biz/Algorithms/BoundingBox.hpp"
#include "Slic3r/Biz/Algorithms/Geometry/ConvexHull.hpp"
#include "Slic3r/Biz/Algorithms/ModelObject.hpp"
#include "Slic3r/Biz/Algorithms/ModelVolume.hpp"
#include "Slic3r/Biz/Algorithms/Point.hpp"
#include "Slic3r/Biz/Algorithms/VirtualExtruder.hpp"
#include "Slic3r/Biz/Algorithms/TriangleSelector.hpp"
#include "Slic3r/Domain/ConfigContainer.hpp"
#include "Slic3r/Biz/Scene/Selection.hpp"
#include "Slic3r/Biz/Preset/IO/PresetMetadataLegacyLoader.hpp"
#include "Slic3r/Biz/Platform/IAppConfigProvider.hpp"

#include "Slic3r/Biz/Algorithms/Bed.hpp"
#include "Slic3r/Biz/Algorithms/Polygon.hpp"
#include "Slic3r/Biz/Scene/BedFactory.hpp"

#include "Slic3r/Biz/Utils/LocalPath.hpp"
#include "Slic3r/Biz/Utils/Transformation.hpp"
#include "Slic3r/Directories.hpp"
#include "Slic3r/Domain/Preset/Bundle.hpp"
#include "Slic3r/Log.hpp"

#include "tl/expected.hpp"

#include <boost/filesystem.hpp>
#include <boost/algorithm/string/predicate.hpp>

#include "Slic3r/Biz/IMessageDialogProvider.hpp"
#include "Slic3r/Biz/I18N.hpp"
#include "Slic3r/Biz/Config/ConfigLegacy.hpp"

#include <algorithm>
#include <map>
#include <ranges>
#include <fmt/format.h>

using Slic3r::Biz::Algorithms::ModelObject::add_volume;

namespace Slic3r::Biz::FileLoadingLogic {

static constexpr const double volume_threshold_inches = 9.0; // 9 = 3*3*3;
static constexpr const double volume_threshold_meters = 0.001; // 0.001 = 0.1*0.1*0.1
static constexpr const double zero_volume             = 0.0000001;

struct FileLoadError
{
    std::string message;
    bool user_cancelled = false;

    static FileLoadError cancelled() { return {"", true}; }
    static FileLoadError error(std::string msg) { return {std::move(msg), false}; }
};

using namespace Domain;

static bool looks_like_imperial_units(const TriangleMeshStats& stats)
{
    return stats.volume < volume_threshold_inches;
}

static bool looks_like_saved_in_meters(const TriangleMeshStats& stats)
{
    return stats.volume < volume_threshold_meters;
}

static bool has_zero_volume(const TriangleMeshStats& stats)
{
    return stats.volume < zero_volume //
        && stats.volume
        >= 0.f; // temporary check for the non-legacy project files, where volume is incorrect
}

static void convert_from_imperial_units(TriangleMesh& mesh)
{
    Vec3f versor = 25.4f * Vec3f::Ones();
    mesh.scale(versor);
}

static void convert_from_meters(TriangleMesh& mesh)
{
    Vec3f versor = 1000.f * Vec3f::Ones();
    mesh.scale(versor);
}

// ToDo may be it's not a better place for this function
// It will be used by CutGizmo in the feature
static TriangleMeshStats get_object_mesh_stats(const ModelObject* object)
{
    TriangleMeshStats full_stats;
    full_stats.volume = 0.f;

    // fill full_stats from all objet's meshes
    for (ModelVolume* volume : object->volumes) {
        const TriangleMeshStats& stats = volume->mesh().stats();

        // initialize full_stats (for repaired errors)
        full_stats.open_edges += stats.open_edges;
        full_stats.repaired_errors.merge(stats.repaired_errors);

        // another used satistics value
        if (volume->is_model_part()) {
            Transform3d trans = object->instances.empty() ?
                volume->get_matrix() :
                (volume->get_matrix() * object->instances[0]->get_matrix());
            full_stats.volume +=
                stats.volume * std::fabs(trans.matrix().block(0, 0, 3, 3).determinant());
            full_stats.number_of_parts += stats.number_of_parts;
        }
    }

    return full_stats;
}

static void convert_to_multipart_object(Model& model)
{
    assert(model.objects.size() >= 2);
    if (model.objects.size() < 2)
        return;

    Model tmp_model = Model();
    tmp_model.add_object();

    ModelObject* object = tmp_model.objects[0];
    object->input_file  = model.objects.front()->input_file;
    object->name = boost::filesystem::path(model.objects.front()->input_file).stem().string();
    // FIXME copy the config etc?

    for (const ModelObject* o : model.objects) {
        for (const ModelVolume* v : o->volumes) {
            // If there are more than one object, put all volumes together
            // Each object may contain any number of volumes and instances
            // The volumes transformations are relative to the object containing them...
            Domain::Transformation trafo_volume = v->get_transformation();
            // Revert the centering operation.
            trafo_volume.set_offset(trafo_volume.get_offset() - o->origin_translation);
            int counter      = 1;
            auto copy_volume = [o, &counter](ModelVolume* new_v)
            {
                assert(new_v != nullptr);
                new_v->name = (counter > 1) ? o->name + "_" + std::to_string(counter++) : o->name;
                return new_v;
            };
            if (o->instances.empty()) {
                copy_volume(object->add_volume(*v))->set_transformation(trafo_volume);
            } else {
                for (const ModelInstance* i : o->instances)
                    // ...so, transform everything to a common reference system (world)
                    copy_volume(object->add_volume(*v))
                        ->set_transformation(i->get_transformation() * trafo_volume);
            }
        }
    }

    // Note: Don't add default insatnce here.
    // It will be added later during put the model on the bed.

    model.clear_objects();
    model.add_object(*object);
}

enum class Answer
{
    Default,
    Yes,
    No
};

static Answer to_answer(const std::optional<bool>& answer)
{
    if (!answer.has_value()) {
        return Answer::Default;
    }

    return *answer ? Answer::Yes : Answer::No;
}

struct StepLoadingMultiple
{
    double linear_precision;
    double angle_precision;
    bool dismiss = false;
};

static void process_mesh(
    ImportedFileData& file_data,
    Answer* answer_convert_from_meters,
    Answer* answer_convert_from_imperial_units,
    IMessageDialogProvider* dialog_provider
)
{
    TriangleMesh& mesh             = file_data.mesh.value();
    const std::string& input_file  = file_data.file_name;
    const TriangleMeshStats& stats = mesh.stats();

    if (looks_like_saved_in_meters(stats)) {
        Answer answer = answer_convert_from_meters ? *answer_convert_from_meters : Answer::Default;
        if (answer_convert_from_meters && *answer_convert_from_meters == Answer::Default) {
            if (dialog_provider) {
                dialog_provider->show_rich_yesno_dialog(
                    _u8L("The object is too small"),
                    fmt::vformat(
                        // TRN {} is the name of the loaded file
                        _u8L(
                            "The dimensions of the object from file {} seem to be defined in meters.\n"
                            "The internal unit of PrusaSlicer is a millimeter. Do you want to recalculate the dimensions of the object?"
                        ),
                        fmt::make_format_args(input_file)
                    ) + "\n",

                    _u8L("Apply to all the remaining small objects being loaded."),
                    [&](bool dlg_answer) { answer = dlg_answer ? Answer::Yes : Answer::No; },
                    [&](bool checked)
                    {
                        if (checked)
                            *answer_convert_from_meters = answer;
                    }
                );
            }
        }

        if (answer == Answer::Yes) {
            convert_from_meters(mesh);
            file_data.is_converted_from_meters = true;
        }
    } else if (looks_like_imperial_units(stats)) {
        Answer answer = answer_convert_from_imperial_units ? *answer_convert_from_imperial_units :
                                                             Answer::Default;
        if (answer_convert_from_imperial_units
            && *answer_convert_from_imperial_units == Answer::Default)
        {
            if (dialog_provider) {
                dialog_provider->show_rich_yesno_dialog(
                    _u8L("The object is too small"),
                    fmt::vformat(
                        // TRN {} is the name of the loaded file
                        _u8L(
                            "The dimensions of the object from file {} seem to be defined in inches.\n"
                            "The internal unit of PrusaSlicer is a millimeter. Do you want to recalculate the dimensions of the object?"
                        ),
                        fmt::make_format_args(input_file)
                    ) + "\n",

                    _u8L("Apply to all the remaining small objects being loaded."),
                    [&](bool dlg_answer) { answer = dlg_answer ? Answer::Yes : Answer::No; },
                    [&](bool checked)
                    {
                        if (checked)
                            *answer_convert_from_imperial_units = answer;
                    }
                );
            }
        }

        if (answer == Answer::Yes) {
            convert_from_imperial_units(mesh);
            file_data.is_converted_from_inches = true;
        }
    }
}

static void remove_objects_with_zero_volume(
    Model& model,
    const std::string& file_name,
    IMessageDialogProvider* dialog_provider
)
{
    if (model.objects.size() == 0)
        return;

    int removed = 0;
    for (int i = int(model.objects.size()) - 1; i >= 0; i--)
        if (has_zero_volume(get_object_mesh_stats(model.objects[i]))) {
            model.delete_object(size_t(i));
            removed++;
        }
    if (removed > 0 && dialog_provider) {
        dialog_provider->show_info_dialog(
            fmt::vformat(
                _L_PLURAL_u8(
                    "Some object size from file {} appears to be zero.\n"
                    "This object has been removed from the model.",
                    "Some objects size from file {} appears to be zero.\n"
                    "These objects have been removed from the model.",
                    removed
                ),
                fmt::make_format_args(file_name)
            ) + "\n",
            _u8L("The size of the object is zero")
        );
    }
}

// The following is only used to convert projects from PS 2.x.
static std::array<int, 2> index2grid_coords(size_t index)
{
    std::array<int, 2> result{0, 0};
    if (index == 0) {
        return result;
    }

    int id = index;
    ++id;
    int a = 1;
    while ((a + 1) * (a + 1) < id)
        ++a;
    id        = id - a * a;
    result[0] = a;
    result[1] = a;
    if (id <= a)
        result[1] = id - 1;
    else
        result[0] = id - a - 1;

    return result;
}

// The following is only used to convert projects from PS 2.x.
static Domain::Vec3d get_bed_translation(int id, double size_x, double size_y, bool legacy_layout)
{
    if (id == 0)
        return Vec3d::Zero();
    int x = 0;
    int y = 0;
    if (legacy_layout)
        x = id;
    else {
        std::array<int, 2> coords{index2grid_coords(id)};
        x = coords[0];
        y = coords[1];
    }

    // As for the m_legacy_layout switch, see comments at definition of bed_gap_relative.
    Vec2d gap    = Vec2d::Ones() * std::min(100., std::hypot(size_x, size_y) * (3. / 10.));
    double gap_x = (legacy_layout ? size_x * (2. / 10.) : gap.x());
    return Vec3d(
        x * (size_x + gap_x),
        y * (size_y + gap.y()), // When using legacy layout, y is zero anyway.
        0.
    );
}

// The following is only used to convert projects from PS 2.x.
// The function fills in bed_offsets in Loaded3MF based on
// instance positions, just like PS 2.x would.
static void infer_bed_positions_and_create_beds(Loaded3MF& loaded_3mf)
{
    if (loaded_3mf.config_containers_data.size() != 1)
        return;
    const auto& cp = loaded_3mf.config_containers_data.front().config_pack;
    std::vector<Vec2d> pts;
    double max_height = 0.;
    if (std::holds_alternative<Domain::ConfigPackFDM>(cp)) {
        pts = std::get<Domain::ConfigPackFDM>(cp)
                  .printer.items.opt("bed_shape")
                  .get<std::vector<Vec2d>>();
        max_height =
            std::get<Domain::ConfigPackFDM>(cp).printer.items.opt("max_print_height").get<double>();
    } else {
        pts = std::get<Domain::ConfigPackSLA>(cp)
                  .sla_printer_settings.items.opt("bed_shape")
                  .get<std::vector<Vec2d>>();
        max_height = std::get<Domain::ConfigPackSLA>(cp)
                         .sla_printer_settings.items.opt("max_print_height")
                         .get<double>();
    }

    Domain::BedCreationData data{
        .type = Algorithms::Bed::detect_bed_type_from_contour(pts),
        .contour = pts,
        .contour_mesh = Algorithms::Bed::bed_contour_as_its(pts),
        .max_print_height = float(max_height)
    };
    auto bed = Domain::Bed::create(data);

    double size_x = bed.contour_aabb_extent().x();
    double size_y = bed.contour_aabb_extent().y();

    std::vector<Domain::BedInstance> bed_instances;
    for (size_t i = 0; i < 9; ++i) {
        bed_instances.emplace_back(bed);
        bed_instances.back().transformation.set_offset(
            get_bed_translation(i, size_x, size_y, false)
        );
    }

    const AABBMesh bed_aabb_mesh     = Algorithms::Bed::bed_contour_as_aabb_mesh(bed);
    const Polygon scaled_bed_contour = Algorithms::Polygon::scaled(bed.contour());

    // Find the max index of occupied beds
    // If there is none occupied, leave at least one bed (index 0)
    int max_bed_index = 0;
    for (ModelObject* mo : loaded_3mf.model.objects) {
        for (ModelInstance* mi : mo->instances) {
            const auto bb = Algorithms::BoundingBox::to_2d(Algorithms::ModelObject::instance_bounding_box(*mo, *mi));
            const auto ch_2d = Algorithms::Point::unscaled(Algorithms::ModelObject::convex_hull_2d(*mo, mi->get_matrix()).points);

            for (int i = 0; i < 9; ++i) {
                Algorithms::Bed::BedInstanceCollisionData bi_collision_data(
                    bed_instances[i],
                    &bed_aabb_mesh,
                    &scaled_bed_contour
                );
                if (contains_2d(bi_collision_data, bb, ch_2d) == Algorithms::Bed::BedContainmentState::Inside) {
                    max_bed_index = std::max(max_bed_index, i);
                    break;
                }
            }
        }
    }

    for (int i = 0; i <= max_bed_index; ++i) {
        const Vec3d& bed_offset = bed_instances[i].transformation.get_offset();
        loaded_3mf.config_containers_data.front().bed_offsets.emplace_back(
            bed_offset.x(),
            bed_offset.y()
        );
    }
}

using OptionalPresetBundle = std::optional<std::reference_wrapper<const Domain::Preset::Bundle>>;

namespace {
void fix_volume_transformation(ModelVolume& volume) {
    if (!volume.emboss_shape.has_value())
        return;
    std::optional<Transform3d> &fix_opt = volume.emboss_shape->legacy_fix_3mf_tr;
    if (!fix_opt.has_value())
        return; // version without storing fix matrix (can't help)

    // The legacy fix expects a mesh centered at its bounding box center.
    Transform3d mesh_trafo = *fix_opt;
    mesh_trafo.translate(-Algorithms::BoundingBox::center(volume.mesh().bounding_box()));

    TriangleMesh mesh = volume.mesh();
    mesh.transform(mesh_trafo, true);

    volume.set_transformation(volume.get_matrix() * mesh_trafo.inverse());
    volume.set_mesh(std::move(mesh));
    Algorithms::ModelVolume::calculate_convex_hull(volume);
    // The SLA points and holes are in mesh coordinates.
    Domain::SLA::transform(volume.sla_support_points, mesh_trafo);
    Domain::SLA::transform(volume.sla_drain_holes, mesh_trafo);

    // data for fix transformation is not useable anymore
    fix_opt.reset();
}

// For legacy 3mf tranform triangles by fix tr mat
void fix_svg_and_text_transformation(Loaded3MF& loaded_3mf) {
    for (ModelObject* object_ptr : loaded_3mf.model.objects) {
        if (object_ptr == nullptr)
            continue; // should not appear but One never know
        for (ModelVolume* volume_ptr: object_ptr->volumes) {
            if (volume_ptr == nullptr)
                continue; // should not appear but One never know
            fix_volume_transformation(*volume_ptr);
        }
    }
}
}

using VolumeTrafos = std::vector<Domain::Transform3d>;
using InstanceTrafos = std::vector<Domain::Transform3d>;

struct Trafos {
    VolumeTrafos volume_trafos;
    InstanceTrafos instance_trafos;
};

class TrafoMap
{
public:
    void insert(const VolumeTrafos& volume_trafos, const Domain::Transform3d& instance_trafo)
    {
        const auto it{std::ranges::find_if(
            m_trafos,
            [&](const Trafos& trafos)
            { return is_approx_equal(volume_trafos, trafos.volume_trafos); }
        )};
        if (it != m_trafos.end()) {
            it->instance_trafos.push_back(instance_trafo);
        } else {
            m_trafos.push_back(Trafos{volume_trafos, {instance_trafo}});
        }
    }

    const std::vector<Trafos>& get_trafos() const
    {
        return m_trafos;
    }

private:
    static bool is_approx_equal(
        const std::vector<Domain::Transform3d>& a,
        const std::vector<Domain::Transform3d>& b
    )
    {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i{}; i < a.size(); ++i) {
            if (!a[i].isApprox(b[i], 1e-6)) {
                return false;
            }
        }

        return true;
    }

    std::vector<Trafos> m_trafos;
};

/* @brief Makes sure that instance transform is just xy translation and rotation
 * around z and bakes everything else directly to the object volumes. */
static void bake_in_legacy_transorms(Loaded3MF& loaded_3mf)
{
    for (ModelObject* object : loaded_3mf.model.objects) {
        TrafoMap trafo_map;

        for (ModelInstance* instance : object->instances) {
            const Domain::Transform3d& instance_trafo{instance->get_matrix()};
            if (changes_z_rotation_or_position(instance_trafo.matrix())) {
                const Domain::SquareMatrix3d rotation{instance_trafo.rotation()};
                const double yaw{std::atan2(rotation(1, 0), rotation(0, 0))};
                const Domain::SquareMatrix3d rotation_z{
                    Eigen::AngleAxisd(yaw, Domain::Vec3d::UnitZ()).toRotationMatrix()
                };
                const Domain::Vec3d translation_xy{
                    instance_trafo.translation().x(),
                    instance_trafo.translation().y(),
                    0.0
                };
                Domain::Transform3d new_instance_trafo{Domain::Transform3d::Identity()};
                new_instance_trafo.translate(translation_xy);
                new_instance_trafo.rotate(rotation_z);

                VolumeTrafos new_volume_trafos;
                for (ModelVolume* volume : object->volumes) {
                    Domain::Transform3d world_transform{
                        instance_trafo * volume->get_transformation().get_matrix()
                    };
                    Domain::Transform3d new_volume_trafo{
                        new_instance_trafo.inverse() * world_transform
                    };
                    new_volume_trafos.push_back(new_volume_trafo);
                }
                trafo_map.insert(new_volume_trafos, new_instance_trafo);
            } else {
                VolumeTrafos volume_trafos;
                for (ModelVolume* volume : object->volumes) {
                    volume_trafos.push_back(volume->get_transformation().get_matrix());
                }
                trafo_map.insert(volume_trafos, instance_trafo);
            }
        }
        if (trafo_map.get_trafos().size() != 1) {
            // This happens if the 3mf contains transformations, such that there is no way to
            // bake them into volume transformations of a **single** object.
            // This should not happen, for older slice3r projects, but in the end anyone can modify
            // the 3mf in any way.

            // If this is a problem **in the wild**, we can always remove this exception and create a
            // new object for each trafo_map[1...N].
            throw Loaded3MFException{
                Read3mfIssue{Read3mfIssueType::legacy_loader_failed, _u8L("Invalid transformations!")}
            };
        }
        const InstanceTrafos& new_instance_trafos{trafo_map.get_trafos().front().instance_trafos};
        const VolumeTrafos& new_volume_trafos{trafo_map.get_trafos().front().volume_trafos};
        ASSERT(object->instances.size() == new_instance_trafos.size());
        ASSERT(object->volumes.size() == new_volume_trafos.size());

        for (std::size_t i{}; i < object->instances.size(); ++i) {
            object->instances[i]->set_transformation(Transformation{new_instance_trafos[i]});
        }
        for (std::size_t i{}; i < object->volumes.size(); ++i) {
            object->volumes[i]->set_transformation(Transformation{new_volume_trafos[i]});
        }
    }
}

// The following function is used to load projects from PS 2.x.
static Loaded3MF load_legacy_project(const std::string& file_path, OptionalPresetBundle bundle)
{
    Loaded3MF loaded_3mf;
    loaded_3mf.config_containers_data.emplace_back();

    auto& config_pack = loaded_3mf.config_containers_data.back().config_pack;
    LegacyPresetMetadata hw_printer;
    std::string error_message;
    if (!Slic3rLegacy::load_3mf_legacy(
            file_path.c_str(),
            config_pack,
            hw_printer,
            &loaded_3mf.model,
            false,
            loaded_3mf.version,
            loaded_3mf.config_containers_data.back().wipe_towers,
            loaded_3mf.config_containers_data.back().custom_gcodes,
            loaded_3mf.config_containers_data.back().virtual_extruders_config,
            &error_message
        ))
        throw Loaded3MFException(Read3mfIssue(
            Read3mfIssueType::legacy_loader_failed,
            error_message.empty() ? _u8L("Loading of legacy 3MF failed.") : error_message
        ));

    // The old slicer did not store HW configuration in the current sense. We must heuristically
    // construct a meaningful SelectedPresetMetadata here by doing something like
    //
    if (bundle.has_value()) {
        auto result =
            Preset::IO::load_legacy_preset_metadata(hw_printer, config_pack, bundle->get(), loaded_3mf.vendor_bundles);
        if (result.has_value()) {
            auto& preset_metadata = loaded_3mf.config_containers_data.front().preset;
            // FIXME: get relevant metadata from DynamicPrintConfig
            // preset_metadata.printer.name = config_pack;
            preset_metadata = result.value();
            const size_t n_tools = preset_metadata.hw_config.tool_count;
            ASSERT(preset_metadata.tools.size() == n_tools);
            if (std::holds_alternative<ConfigPackFDM>(config_pack)) {
                auto& fdm_config = std::get<ConfigPackFDM>(config_pack);
                if (fdm_config.tool.size() > n_tools) {
                    fdm_config.tool.resize(n_tools);
                    hw_printer.tools.resize(n_tools);
                    fdm_config.resize_tool_parity_items(n_tools, true);
                }
                ASSERT(fdm_config.tool.size() == preset_metadata.tools.size());
                ASSERT(hw_printer.tools.size() == preset_metadata.tools.size());
            }

            const std::size_t slot_count{preset_metadata.hw_config.material_slot_count()};
            // If there is a single material for a multi slot printer,
            // copy the first material to all the slots.
            if (preset_metadata.materials.size() == 1 && slot_count > 1) {
                Domain::ConfigPackFDM* config_pack_fdm{std::get_if<Domain::ConfigPackFDM>(&config_pack)};
                while (preset_metadata.materials.size() < slot_count) {
                    preset_metadata.materials.push_back(preset_metadata.materials.front());
                    if (config_pack_fdm) {
                        config_pack_fdm->filament.push_back(config_pack_fdm->filament.front());
                    }
                }
            }

            ASSERT(preset_metadata.materials.size() == slot_count);
        } else
            throw Loaded3MFException(
                Read3mfIssue(Read3mfIssueType::legacy_loader_failed, result.error())
            );
    }
    //
    // This will provide enough info to create a complete Preset further down the road.

    // Old project did not store bed positions explicitly.
    if (loaded_3mf.version && *loaded_3mf.version < Semver(3, 0, 0)) {
        infer_bed_positions_and_create_beds(loaded_3mf);
    
        // Old project contain baked tranformation matrix of the volumes.
        fix_svg_and_text_transformation(loaded_3mf);
    }

    bake_in_legacy_transorms(loaded_3mf);

    loaded_3mf.filepath_3mf = file_path;
    return loaded_3mf;
}

static Loaded3MF with_right_handed_instances(Loaded3MF loaded_3mf)
{
    for (ModelObject* object : loaded_3mf.model.objects) {
        Biz::Algorithms::ModelObject::normalize_instance_handedness(*object);
    }
    return loaded_3mf;
}

Loaded3MF
load_from_project(const boost::filesystem::path& project_file_path, OptionalPresetBundle bundle)
{
    const std::string project_file_name = project_file_path.string();
    try {
        return with_right_handed_instances(load_3mf(project_file_name));
    } catch (const Loaded3MFException& e) {
        if (e.issue.type != Read3mfIssueType::legacy_loader_required)
            throw;
    }
    return with_right_handed_instances(load_legacy_project(project_file_name, bundle));
}

static std::string skipped_painting_warning_text(const Read3mfIssues& issues)
{
    const auto issue_it{std::ranges::find(
        issues.issues,
        Read3mfIssueType::facets_newer_version_skipped,
        &Read3mfIssue::type
    )};
    ASSERT(issue_it != issues.issues.end());

    std::string painting_names;
    for (const Read3mfIssueData& source : issue_it->sources) {
        painting_names += (painting_names.empty() ? "" : ", ") + source.first;
    }

    return fmt::vformat(
        _u8L(
            // TRN {} is a comma-separated list of the skipped painting types
            // (e.g. "fuzzy skin, seam")
            "Some painting in the 3MF file was created with a newer, unsupported version of "
            "PrusaSlicer and was not loaded: {}. The geometry was loaded without it."
        ),
        fmt::make_format_args(painting_names)
    );
}

// Model with one object of the mesh of an OBJ: the most used color is the extruder of the volume,
// triangles with another color are painted. Color i of the file is painting state / extruder i + 1.
static Domain::Model make_colored_obj_model(
    const Domain::TriangleMesh& mesh,
    const Format::ObjColors::Coloring& coloring,
    const std::string& name,
    const boost::filesystem::path& path
)
{
    Domain::Model model;
    Domain::ModelObject* object = model.add_object();
    object->name                = name;
    object->input_file          = path.string();
    Domain::ModelVolume* volume = Biz::Algorithms::ModelObject::add_volume(object, mesh);

    const std::vector<unsigned>& states = coloring.face_state;
    std::map<unsigned, std::size_t> histogram;
    for (const unsigned state : states)
        if (state != 0)
            ++histogram[state];

    unsigned main_state      = 0;
    std::size_t main_count   = 0;
    for (const auto& [state, count] : histogram)
        if (count > main_count) {
            main_state = state;
            main_count = count;
        }
    if (main_state == 0)
        return model;

    volume->volume_settings.overrides.set("extruder", static_cast<int>(main_state));
    if (histogram.size() == 1 && main_count == states.size())
        return model; // single colored

    auto& facets = volume->mm_segmentation_facets;
    facets.reserve(static_cast<int>(states.size()));
    bool any = false;
    for (std::size_t i = 0; i < states.size(); ++i) {
        if (states[i] == 0 || states[i] == main_state)
            continue;
        facets.set_triangle_from_string(
            static_cast<int>(i), Format::ColorImport::encode_leaf_state(states[i])
        );
        any = true;
    }
    facets.shrink_to_fit();
    if (any) {
        // Unpainted triangles are not stored. They keep the state NONE (= extruder of the volume).
        auto& splitting_data = facets.triangle_splitting_data;
        if (splitting_data.triangles_to_split.size() < states.size())
            splitting_data.used_states[static_cast<size_t>(Domain::TriangleSelector::TriangleStateType::NONE)] = true;
    }
    return model;
}

std::optional<Domain::ImportedColors> peek_obj_colors(const boost::filesystem::path& file_path)
{
    if (!boost::algorithm::iends_with(file_path.string(), ".obj"))
        return std::nullopt;
    auto loaded = Biz::load_obj_colored(file_path.string());
    if (!loaded || !loaded->coloring.has_value() || loaded->coloring->colors.size() < 2)
        return std::nullopt;

    Domain::ImportedColors imported;
    for (const Format::ColorImport::Rgba& color : loaded->coloring->colors)
        imported.hex_colors.push_back(Format::ColorImport::to_hex(color));
    imported.used.assign(imported.hex_colors.size(), true);
    return imported;
}

static tl::expected<ImportedFileData, FileLoadError> read_data_from_file(
    const boost::filesystem::path& input_file_path,
    IMessageDialogProvider* dialog_provider,
    StepImportSettings* step_settings,
    StepLoadingMultiple* step_loading_multiple,
    bool with_project_colors
)
{
    ImportedFileData ret = {input_file_path.filename().string(), input_file_path};
    std::string path_str = input_file_path.string();
    const bool is_stl = boost::algorithm::iends_with(path_str, ".stl");
    const bool is_3mf = boost::algorithm::iends_with(path_str, ".3mf");
    const bool is_obj = boost::algorithm::iends_with(path_str, ".obj");
    const bool is_svg = boost::algorithm::iends_with(path_str, ".svg");
    const bool is_step = boost::algorithm::iends_with(path_str, ".step") ||
                         boost::algorithm::iends_with(path_str, ".stp");
    if (is_obj) {
        auto loaded_obj = Biz::load_obj_colored(path_str);
        if (!loaded_obj)
            return tl::make_unexpected(FileLoadError::error(loaded_obj.error()));
        ret.mesh = std::move(loaded_obj->mesh);
        // A single color says nothing the extruder of the object doesn't: only files with several colors are painted.
        if (loaded_obj->coloring.has_value() && loaded_obj->coloring->colors.size() >= 2)
            ret.obj_coloring = std::move(loaded_obj->coloring);
        return ret;
    }
    if (is_stl) {
        auto loaded_mesh = Biz::load_stl(path_str);
        if (loaded_mesh) {
            Domain::TriangleMesh mesh = loaded_mesh.value();
            ret.mesh                  = mesh;
            return ret;
        }
        return tl::make_unexpected(FileLoadError::error(loaded_mesh.error()));
    }
    if (is_3mf) {
        try {
            Loaded3MF loaded_3mf = load_from_project(input_file_path, std::nullopt);
            if (loaded_3mf.model.objects.empty()) {
                return tl::make_unexpected(FileLoadError::error(
                    fmt::vformat(
                        // TRN {} is the name of the loaded 3MF file
                        _u8L("Model from {} couldn't be read because it's empty."),
                        fmt::make_format_args(ret.file_name)
                    )
                ));
            }

            if (dialog_provider
                && loaded_3mf.issues_map.has_issue(Read3mfIssueType::facets_newer_version_skipped))
            {
                dialog_provider->show_info_dialog(
                    skipped_painting_warning_text(loaded_3mf.issues_map),
                    _u8L("Loading 3MF file")
                );
            }

            // ColorSlicer: a PrusaSlicer project has colors too, the ones of its extruders.
            if (with_project_colors) {
                ProjectFileColors::collect(loaded_3mf);
            }
            ret.model             = loaded_3mf.model;
            ret.geometry_only_3mf = true;
            ret.file_colors       = std::move(loaded_3mf.file_colors);
            ret.file_colors_used  = std::move(loaded_3mf.file_colors_used);
            return ret;
        } catch (const Loaded3MFException& e) {
            return tl::make_unexpected(FileLoadError::error(
                fmt::vformat(
                    // TRN 1st {} is the name of the 3MF file, 2nd {} is the error message
                    _u8L("Failed to load model from 3MF file {}. {}"),
                    fmt::make_format_args(ret.file_name, e.issue.msg)
                )
            ));
        }
    } else if (is_step) {
        std::optional<std::pair<double, double>> step_linear_and_angle_deflections;
        if (step_settings) {
            double linear_precision = step_settings->linear_precision;
            double angle_precision = step_settings->angle_precision;
            bool show_dialog = step_settings->show_dialog;

            // Check if we should skip the dialog because "Apply to all" was clicked on a previous file
            if (step_loading_multiple && step_loading_multiple->dismiss) {
                linear_precision = step_loading_multiple->linear_precision;
                angle_precision = step_loading_multiple->angle_precision;
                show_dialog = false;
            }

            if (show_dialog && dialog_provider != nullptr) {
                auto dialog_result = dialog_provider->show_load_step_dialog(
                    input_file_path.filename().string(),
                    linear_precision,
                    angle_precision,
                    step_loading_multiple != nullptr  // Show "Apply to all" button only when loading multiple files
                );
                if (!dialog_result)
                {
                    // User cancelled the dialog
                    return tl::make_unexpected(FileLoadError::cancelled());
                }

                linear_precision = dialog_result->linear_precision;
                angle_precision = dialog_result->angle_precision;
                if (dialog_result->do_not_show_again) {
                    step_settings->show_dialog = false;
                }
                step_settings->linear_precision = linear_precision;
                step_settings->angle_precision  = angle_precision;
                step_settings->changed          = true;

                // If "Apply to all" was clicked, store the values and suppress dialog for remaining files
                if (dialog_result->apply_to_all && step_loading_multiple) {
                    step_loading_multiple->linear_precision = linear_precision;
                    step_loading_multiple->angle_precision = angle_precision;
                    step_loading_multiple->dismiss = true;
                }
            }

            step_linear_and_angle_deflections = std::make_pair(linear_precision, angle_precision);
        }

        auto out = load_step(input_file_path.string(), step_linear_and_angle_deflections);
        if (out) {
            ret.model = std::move(out.value());
            return ret;
        } else {
            return tl::make_unexpected(FileLoadError::error(out.error()));
        }
    } else if (is_svg) {
        auto result = Biz::load_svg(path_str);
        if (!result) {
            return tl::make_unexpected(FileLoadError::error(result.error()));
        }
        ret.model = std::move(result.value());
        return ret;
    }

    return tl::make_unexpected(FileLoadError::error(_u8L(
        "Unknown file format. Input file must have .stl, .obj, .step/.stp, .svg, .amf(.xml) or extension .3mf(.zip)."
    )));
}

// Loading model from a file, it may be a simple geometry file as STL or OBJ, however it may be a project file as well.
static tl::expected<ImportedFileData, FileLoadError> read_and_process_file(
    const boost::filesystem::path& input_file_path,
    int tool_count,
    IMessageDialogProvider* dialog_provider,
    StepImportSettings* step_settings,
    Answer* answer_convert_from_meters         = nullptr,
    Answer* answer_convert_from_imperial_units = nullptr,
    StepLoadingMultiple* step_loading_multiple = nullptr,
    bool with_project_colors                   = false
)
{
    auto data = read_data_from_file(
        input_file_path,
        dialog_provider,
        step_settings,
        step_loading_multiple,
        with_project_colors
    );
    if (!data) {
        return data;
    }

    const std::string file_name = input_file_path.filename().string();
    if (data.value().model) {
        Model& model = data.value().model.value();
        remove_objects_with_zero_volume(model, file_name, dialog_provider);
    } else if (data.value().mesh) {
        TriangleMesh& mesh = data.value().mesh.value();
        if (has_zero_volume(mesh.stats())) {
            return tl::make_unexpected(FileLoadError::error(
                fmt::vformat(
                    // TRN {} is the name of the loaded file
                    _u8L("Mesh from file {} has zero volume. It will not be loaded."),
                    fmt::make_format_args(file_name)
                )
            ));
        }
        process_mesh(
            data.value(),
            answer_convert_from_meters,
            answer_convert_from_imperial_units,
            dialog_provider
        );
        if (data.value().obj_coloring.has_value()) {
            // OBJ with colors: from here on it is a painted model, like a 3MF written by another application.
            ImportedFileData& result = data.value();
            result.model       = make_colored_obj_model(*result.mesh, *result.obj_coloring, file_name, result.file_path);
            result.file_colors = result.obj_coloring->colors;
            result.mesh.reset();
            result.obj_coloring.reset();
        }
    } else {
        return tl::make_unexpected(FileLoadError::error(_u8L("There is no data for either the mesh or the model.")));
    }

    return data;
}

std::optional<StepImportSettings> load_step_import_settings()
{
    Platform::PlatformServices& platform_services = Platform::PlatformServices::instance();
    if (!platform_services.has_app_config_provider()) {
        return std::nullopt;
    }
    const Platform::IAppConfigProvider& app_config = platform_services.app_config_provider();
    return StepImportSettings{
        .linear_precision = app_config.get_step_linear_precision(),
        .angle_precision  = app_config.get_step_angle_precision(),
        .show_dialog      = app_config.get_show_step_import_parameters()
    };
}

void store_step_import_settings(const StepImportSettings& settings)
{
    Platform::PlatformServices& platform_services = Platform::PlatformServices::instance();
    if (!settings.changed || !platform_services.has_app_config_provider()) {
        return;
    }
    Platform::IAppConfigProvider& app_config = platform_services.app_config_provider();
    if (!settings.show_dialog) {
        app_config.set_show_step_import_parameters(false);
    }
    app_config.set_step_linear_precision(settings.linear_precision);
    app_config.set_step_angle_precision(settings.angle_precision);
}

std::vector<ImportedFileData> read_files_for_import(
    const std::vector<boost::filesystem::path>& input_file_paths,
    int tool_count,
    IMessageDialogProvider* dialog_provider,
    StepImportSettings* step_settings,
    const FileOpen::FileLoadProgressFn& on_progress,
    const ImportOptions& options
)
{
    Answer answer_convert_from_meters         = to_answer(options.convert_units);
    Answer answer_convert_from_imperial_units = to_answer(options.convert_units);
    StepLoadingMultiple step_loading_multiple;

    std::vector<ImportedFileData> ret;
    std::string errors;

    std::unique_ptr<Domain::Model> extra_model;
    {
        // We are offering the option to convert loaded meshes into multi-part objects only
        // if all meshes are loaded from non-project files and
        // the files are intended for multi-tool printers.
        bool can_convert_to_multipart = input_file_paths.size() > 1 && tool_count > 1;
        for (const auto& path : input_file_paths) {
            if (boost::algorithm::iequals(path.extension().string(), ".3mf")) {
                // To avoid mishmash we don't allow to any changes,
                // if we load some 3mf during multiple files import
                can_convert_to_multipart = false;
            }
        }

        // To enable converting loaded meshes into a multi-part object,
        // we need a model containing separate objects based on those meshes.
        if (can_convert_to_multipart)
            extra_model = std::make_unique<Domain::Model>();
    }

    for (size_t file_index = 0; file_index < input_file_paths.size(); ++file_index) {
        const boost::filesystem::path& path = input_file_paths[file_index];
        if (on_progress) {
            on_progress(
                FileOpen::FileLoadStage::Reading,
                {path.filename().string(), file_index, input_file_paths.size()}
            );
        }

        auto data = read_and_process_file(
            path,
            tool_count,
            dialog_provider,
            step_settings,
            &answer_convert_from_meters,
            &answer_convert_from_imperial_units,
            input_file_paths.size() > 1 ? &step_loading_multiple : nullptr,
            true
        );

        if (!data) {
            // Only accumulate actual errors, skip if user cancelled
            if (!data.error().user_cancelled) {
                errors += data.error().message + "\n";
            }
        } else if (data.value().model.has_value() && data.value().model->objects.empty()) {
            continue;
        } else {
            if (extra_model && data.value().mesh) {
                ModelObject* new_object = extra_model->add_object();
                new_object->name        = path.filename().string();
                new_object->input_file  = path.string();

                ModelVolume* new_volume = add_volume(new_object, data.value().mesh.value());
                new_volume->source.is_converted_from_inches = data.value().is_converted_from_inches;
                new_volume->source.is_converted_from_meters = data.value().is_converted_from_meters;
            } else {
                ret.emplace_back(data.value());
            }
        }
    }

    if (extra_model) {
        bool convert = false;
        if (extra_model->objects.size() > 1) {
            extra_model->add_default_instances();

            if (options.merge_into_one_object.has_value()) {
                convert = *options.merge_into_one_object;
            } else if (dialog_provider) {
                // Check if the user actually wants to apply the conversion.
                dialog_provider->show_yesno_dialog(
                    _u8L("Multi-part object detected"),
                    _u8L(
                        "Multiple objects were loaded for a multi-material printer.\n"
                        "Instead of considering them as multiple objects, should I consider\n"
                        "these files to represent a single object having multiple parts?"
                    ),
                    [&](bool answer) { convert = answer; }
                );
            }

            if (convert) {
                // Perform a conversion and return processed model
                convert_to_multipart_object(*extra_model);
                ImportedFileData data;
                data.model = *extra_model;
                ret.emplace_back(data);
            }
        }

        if (!convert) {
            // Otherwise we need to return the separate meshes
            for (const ModelObject* object : extra_model->objects) {
                const ModelVolume& volume = *object->volumes.front();

                ImportedFileData data;
                data.file_name                = object->name;
                data.file_path                = object->input_file;
                data.mesh                     = volume.mesh();
                data.is_converted_from_inches = volume.source.is_converted_from_inches;
                data.is_converted_from_meters = volume.source.is_converted_from_meters;
                ret.emplace_back(data);
            }
        }
    }

    if (!errors.empty() && dialog_provider) {
        dialog_provider->show_error_dialog(errors, _u8L("Files import") + ":");
    }

    return ret;
}

static Project convert_to_project(Loaded3MF&& loaded_3mf, IMessageDialogProvider* dialog_provider)
{
    Project project;
    if (loaded_3mf.config_containers_data.empty()) {
        // 3MF file with unavailable configuration (e.g. from BambuStudio, OrcaSlicer).
        // Load only the geometry.
        const bool has_colors   = !loaded_3mf.file_colors.empty();
        const bool has_settings = !loaded_3mf.file_print_settings.empty();
        if (dialog_provider) {
            std::string message;
            if (has_colors && has_settings)
                message = _u8L(
                    "The 3MF file does not contain PrusaSlicer configuration. "
                    "Geometry, colors and print settings were loaded."
                );
            else if (has_settings)
                message = _u8L(
                    "The 3MF file does not contain PrusaSlicer configuration. "
                    "Geometry and print settings were loaded."
                );
            else if (has_colors)
                message = _u8L(
                    "The 3MF file does not contain PrusaSlicer configuration. "
                    "Only geometry and colors were loaded."
                );
            else
                message = _u8L(
                    "The 3MF file does not contain PrusaSlicer configuration. "
                    "Only geometry was loaded."
                );
            dialog_provider->show_info_dialog(message, _u8L("Loading 3MF file"));
        }

        if (has_colors) {
            Domain::ImportedColors imported;
            for (const Format::ColorImport::Rgba& color : loaded_3mf.file_colors)
                imported.hex_colors.push_back(Format::ColorImport::to_hex(color));
            imported.used = loaded_3mf.file_colors_used;
            imported.used.resize(imported.hex_colors.size(), true);
            project.imported_colors() = std::move(imported);
        }

        project.imported_print_settings() = loaded_3mf.file_print_settings;
        project.imported_plates()         = std::move(loaded_3mf.file_plates);

        project.set_metadata(loaded_3mf.metadata);
        project.set_file_path(loaded_3mf.filepath_3mf);
        project.model() = std::move(loaded_3mf.model);
        return project;
    }

    if (loaded_3mf.config_containers_data.front().preset.hw_config.id.empty()) {
        // If we are here, then legacy project was loaded.
        // Implementation of the config loading is not completed jet, so we can't create a correct project
        if (dialog_provider) {
            dialog_provider->show_info_dialog(
                "Loading legacy 3MF projects is not supported yet.",
                "Load legacy 3mf file."
            );
        }
        return project;
    }

    if (dialog_provider
        && loaded_3mf.issues_map.has_issue(Read3mfIssueType::facets_newer_version_skipped))
    {
        dialog_provider->show_info_dialog(
            skipped_painting_warning_text(loaded_3mf.issues_map),
            _u8L("Loading 3MF file")
        );
    }

    project.set_metadata(loaded_3mf.metadata);
    project.set_file_path(loaded_3mf.filepath_3mf);
    project.model() = std::move(loaded_3mf.model);

    for (const Loaded3MF::ConfigContainerData& cc_data : loaded_3mf.config_containers_data) {
        project.config_containers().emplace_back(std::make_unique<Domain::ConfigContainer>());
        ConfigContainer& cc           = *project.config_containers().back().get();
        auto& mutable_selected_preset = cc.mutable_selected_preset();
        mutable_selected_preset =
            Domain::Preset::SelectedPreset::make(cc_data.preset, cc_data.config_pack);
        cc.physical_printer_selection() = cc_data.physical_printer;

        if (const auto& fdm_config_pack = std::get_if<Domain::ConfigPackFDM>(&cc_data.config_pack)) {
            cc.project_settings() = fdm_config_pack->project;
            if (!cc_data.virtual_extruders_config.virtual_extruders.empty()) {
                cc.virtual_extruders() = Algorithms::VirtualExtruder::compatible_virtual_extruders(
                    Algorithms::VirtualExtruder::normalize_virtual_extruders(
                        cc_data.virtual_extruders_config.virtual_extruders
                    ),
                    static_cast<unsigned int>(cc.selected_preset().hw_config.material_slot_count())
                );
            }
        } else if (const auto& sla_config_pack = std::get_if<Domain::ConfigPackSLA>(&cc_data.config_pack)) {
            cc.sla_project_settings() = sla_config_pack->sla_project_settings;
        } else {
            PANIC("Unhandled variant of config pack");
        }

        // Always add one bed instance.
        cc.set_bed(Scene::get_or_create_bed(project.bed_container(), cc, resources_dir()));
        cc.add_bed_instance();

        for (size_t bed_idx = 0; bed_idx < cc_data.bed_offsets.size(); ++bed_idx) {
            const Vec2d& bed_offset = cc_data.bed_offsets[bed_idx];
            if (bed_idx != 0)
                cc.add_bed_instance();
            cc.bed_instances().back().get()->transformation.set_offset(
                Domain::Vec3d(bed_offset.x(), bed_offset.y(), 0.)
            );
            const auto wipe_tower_it{cc_data.wipe_towers.find(bed_idx)};
            if (wipe_tower_it != cc_data.wipe_towers.end()) {
                cc.bed_instances().back()->wipe_tower = cc_data.wipe_towers.at(bed_idx);
            }
            const auto custom_gcode_it{cc_data.custom_gcodes.find(bed_idx)};
            if (custom_gcode_it != cc_data.custom_gcodes.end()) {
                cc.bed_instances().back()->custom_gcode = custom_gcode_it->second;
            }
        }
    }

    return project;
}

void clear_remote_bed_files(Domain::ConfigPack& config_pack, const Domain::Preset::Bundle& bundle)
{
    ConfigBox* printer = nullptr;
    if (auto* fdm = std::get_if<Domain::ConfigPackFDM>(&config_pack)) {
        printer = &fdm->printer;
    } else if (auto* sla = std::get_if<Domain::ConfigPackSLA>(&config_pack)) {
        printer = &sla->sla_printer_settings;
    }
    if (printer == nullptr) {
        return;
    }

    const auto installed = [&bundle](const std::string& key, const std::string& value)
    {
        for (const auto& printer_presets : bundle.evaluated_presets | std::views::values) {
            for (const Domain::Preset::EvaluatedPrinterPreset& printer_preset : printer_presets) {
                if (printer_preset.preset.origin == Domain::Preset::PresetOrigin::Runtime) {
                    continue;
                }
                const ConstFindResult found = printer_preset.preset.config_box().find(key);
                if (found.item != nullptr && found.item->holds_alternative<std::string>()
                    && found.item->get<std::string>() == value)
                {
                    return true;
                }
            }
        }
        return false;
    };

    for (const std::string key : {"bed_custom_texture", "bed_custom_model"}) {
        for (ConfigItem* item : {printer->items.find(key), printer->overrides.find(key)}) {
            if (item == nullptr || !item->holds_alternative<std::string>()) {
                continue;
            }
            const std::string value = item->get<std::string>();
            if (Utils::is_local_path(value) || installed(key, value)) {
                continue;
            }
            SPDLOG_WARN("Ignoring {} \"{}\" of a project, it is not a local path.", key, value);
            item->set(std::string{});
        }
    }
}

ProjectLoadData load_file_as_project(
    const boost::filesystem::path& project_file_path,
    const Domain::Preset::Bundle& bundle,
    IMessageDialogProvider* dialog_provider,
    const FileOpen::FileLoadProgressFn& on_progress
)
{
    const auto report_stage{
        [&on_progress, payload = FileOpen::FileLoadProgressPayload{project_file_path.filename().string()}](
            FileOpen::FileLoadStage stage
        )
        {
            if (on_progress) {
                on_progress(stage, payload);
            }
        }
    };

    report_stage(FileOpen::FileLoadStage::Reading);
    Loaded3MF loaded_3mf = load_from_project(project_file_path, bundle);
    for (Loaded3MF::ConfigContainerData& cc_data : loaded_3mf.config_containers_data) {
        clear_remote_bed_files(cc_data.config_pack, bundle);
    }

    report_stage(FileOpen::FileLoadStage::Converting);
    if (!loaded_3mf.model.objects.empty()) {
        remove_objects_with_zero_volume(
            loaded_3mf.model,
            project_file_path.filename().string(),
            dialog_provider
        );
    }

    auto vendor_bundles = loaded_3mf.vendor_bundles;
    return {convert_to_project(std::move(loaded_3mf), dialog_provider), vendor_bundles};
}

namespace {

/// The extruder of the settings, and the ones of the infill, of the supports...
void remap_settings_extruders(
    Domain::ConfigBox& settings,
    const std::vector<unsigned>& extruder_of_state
)
{
    // Nothing when the item names no extruder that changes.
    const auto new_extruder = [&extruder_of_state](const ConfigItem& item) -> std::optional<int>
    {
        const bool is_extruder = item.name() == "extruder"
            || item.def().option_group
                == Domain::ConfigItemDef::OptionGroup::Print_MultiMaterial_ExtruderAssignment;
        if (!is_extruder)
            return std::nullopt;
        const int extruder = item.get<int>();
        if (extruder <= 0 || static_cast<size_t>(extruder) > extruder_of_state.size())
            return std::nullopt;
        return static_cast<int>(extruder_of_state[static_cast<size_t>(extruder) - 1]);
    };

    for (ConfigItem& item : settings.items.all_items())
        if (const std::optional<int> extruder = new_extruder(item))
            item.set(*extruder);
    std::vector<std::pair<std::string, int>> overrides;
    for (const ConfigItem& item : settings.overrides.overridden_items())
        if (const std::optional<int> extruder = new_extruder(item))
            overrides.emplace_back(item.name(), *extruder);
    for (const auto& [name, extruder] : overrides) {
        if (extruder == 0)
            settings.overrides.disable(name);
        else
            settings.overrides.set(name, extruder);
    }
}

} // namespace

void remap_objects_extruders(
    const std::vector<ModelObject*>& objects,
    const std::vector<unsigned>& extruder_of_state
)
{
    using Domain::TriangleSelector::TriangleStateType;

    for (ModelObject* object : objects) {
        if (object == nullptr)
            continue;
        remap_settings_extruders(object->object_settings, extruder_of_state);
        for (auto& [range, settings] : object->layer_config_ranges)
            remap_settings_extruders(settings, extruder_of_state);
        const int object_extruder = object->object_settings.items.opt("extruder").get<int>();
        for (ModelVolume* volume : object->volumes) {
            remap_settings_extruders(volume->volume_settings, extruder_of_state);
            if (!volume->is_mm_painted())
                continue;
            const std::optional<ConfigItem> item =
                volume->volume_settings.overrides.get("extruder");
            const size_t volume_extruder = static_cast<size_t>(std::max(
                item.has_value() && item->get<int>() > 0 ? item->get<int>() : object_extruder,
                0
            ));

            // Only the states of the volume: a large painting that does not change is not rebuilt.
            const std::vector<bool>& used_states =
                volume->mm_segmentation_facets.get_data().used_states;
            std::map<TriangleStateType, TriangleStateType> state_remap;
            for (size_t i = 0; i < extruder_of_state.size() && i + 1 < used_states.size(); ++i) {
                const size_t from = i + 1;
                const size_t to =
                    extruder_of_state[i] == volume_extruder ? 0 : extruder_of_state[i];
                if (from != to
                    && used_states[from]
                    && to < Domain::TriangleSelector::TRIANGLE_STATE_TYPE_COUNT)
                    state_remap.emplace(
                        static_cast<TriangleStateType>(from),
                        static_cast<TriangleStateType>(to)
                    );
            }
            if (state_remap.empty())
                continue;

            Biz::Algorithms::TriangleSelector selector(volume->mesh());
            selector.deserialize(volume->mm_segmentation_facets.get_data(), false);
            selector.remap_states(state_remap);
            volume->mm_segmentation_facets.set_data(selector.serialize());
        }
    }
}

void remap_model_extruders(Domain::Model& model, const std::vector<unsigned>& extruder_of_state)
{
    remap_objects_extruders(model.objects, extruder_of_state);
}

void apply_imported_colors(Domain::Project& project, Domain::ConfigContainer& config_container)
{
    if (!project.imported_colors().has_value())
        return;
    const Domain::ImportedColors imported = std::move(*project.imported_colors());
    project.imported_colors().reset();

    if (config_container.print_technology() != Domain::PrinterTechnology::FFF)
        return;

    std::vector<Format::ColorImport::Rgba> file_colors;
    for (const std::string& hex : imported.hex_colors)
        file_colors.push_back(Format::ColorImport::parse_color(hex).value_or(Format::ColorImport::Rgba{}));

    const size_t slot_count = std::max<size_t>(
        static_cast<size_t>(std::max<int>(config_container.selected_preset().hw_config.material_slot_count(), 0)),
        1
    );
    const Format::ColorImport::ExtruderPlan plan =
        Format::ColorImport::plan_extruders(file_colors, imported.used, slot_count);
    if (plan.extruder_colors.empty())
        return;

    ConfigItem* colour_item = config_container.project_settings().items.find("extruder_colour");
    if (ConfigItem* item = colour_item) {
        std::vector<std::string> colors = item->get<std::vector<std::string>>();
        colors.resize(std::max(colors.size(), plan.extruder_colors.size()));
        for (size_t i = 0; i < plan.extruder_colors.size(); ++i)
            colors[i] = Format::ColorImport::to_hex(plan.extruder_colors[i]);
        item->set(colors);
    }

    remap_model_extruders(project.model(), plan.extruder_of_file_color);
}

namespace {
/// ColorSlicer: marks in @p used the extruders (states) @p object prints with.
void mark_object_used(const ModelObject& object, std::vector<bool>& used)
{
    const auto mark = [&used](int extruder) {
        const int e = extruder <= 0 ? 1 : extruder;
        if (static_cast<size_t>(e) <= used.size())
            used[static_cast<size_t>(e) - 1] = true;
    };
    const ConfigItem* object_extruder = object.object_settings.items.find("extruder");
    const int object_e = object_extruder ? object_extruder->get<int>() : 0;
    for (const ModelVolume* volume : object.volumes) {
        if (volume == nullptr || !volume->is_model_part())
            continue;
        const std::optional<ConfigItem> v = volume->volume_settings.overrides.get("extruder");
        mark(v.has_value() && v->get<int>() > 0 ? v->get<int>() : object_e);
        if (volume->is_mm_painted()) {
            const std::vector<bool>& states = volume->mm_segmentation_facets.get_data().used_states;
            for (size_t s = 1; s < states.size() && s <= used.size(); ++s)
                if (states[s])
                    used[s - 1] = true;
        }
    }
}

/// ColorSlicer: for every object of the model, the first plate that has one of its instances.
std::vector<std::optional<size_t>> object_plates(Domain::Project& project)
{
    std::vector<std::optional<size_t>> plate_of(project.model().objects.size());
    if (!project.imported_plates().has_value())
        return plate_of;
    const auto& plates = project.imported_plates()->instances;
    for (size_t p = 0; p < plates.size(); ++p)
        for (const auto& [o, i] : plates[p])
            if (o < plate_of.size() && !plate_of[o].has_value())
                plate_of[o] = p;
    return plate_of;
}
} // namespace

std::vector<bool> used_extruders(const Domain::Model& model, std::size_t slot_count)
{
    std::vector<bool> used(slot_count, false);
    for (const ModelObject* object : model.objects)
        if (object != nullptr)
            mark_object_used(*object, used);
    return used;
}

std::vector<size_t> plate_color_groups(Domain::Project& project)
{
    if (!project.imported_colors().has_value() || !project.imported_plates().has_value())
        return {};
    const size_t plate_count = project.imported_plates()->instances.size();
    if (plate_count < 2)
        return {};
    const size_t color_count = project.imported_colors()->hex_colors.size();

    std::vector<std::vector<bool>> used(plate_count, std::vector<bool>(color_count, false));
    const std::vector<std::optional<size_t>> plate_of = object_plates(project);
    for (size_t o = 0; o < plate_of.size(); ++o)
        if (plate_of[o].has_value() && project.model().objects[o] != nullptr)
            mark_object_used(*project.model().objects[o], used[*plate_of[o]]);

    // Plates that print with the same colors share a printer group; a plate without colors joins
    // the first group.
    std::vector<size_t> group_of(plate_count, 0);
    std::vector<std::vector<bool>> group_colors;
    for (size_t p = 0; p < plate_count; ++p) {
        if (std::ranges::none_of(used[p], [](bool u) { return u; }))
            continue;
        const auto it = std::ranges::find(group_colors, used[p]);
        if (it != group_colors.end()) {
            group_of[p] = static_cast<size_t>(it - group_colors.begin());
        } else {
            group_of[p] = group_colors.size();
            group_colors.push_back(used[p]);
        }
    }
    if (group_colors.size() < 2)
        return {};
    return group_of;
}

void apply_imported_colors_by_group(
    Domain::Project& project,
    const std::vector<Domain::ConfigContainer*>& group_containers,
    const std::vector<size_t>& group_of_plate
)
{
    if (!project.imported_colors().has_value() || group_containers.empty())
        return;
    const Domain::ImportedColors imported = std::move(*project.imported_colors());
    project.imported_colors().reset();

    std::vector<Format::ColorImport::Rgba> file_colors;
    for (const std::string& hex : imported.hex_colors)
        file_colors.push_back(Format::ColorImport::parse_color(hex).value_or(Format::ColorImport::Rgba{}));

    // Objects of every group; objects on no plate go with the first group.
    std::vector<std::vector<ModelObject*>> objects(group_containers.size());
    const std::vector<std::optional<size_t>> plate_of = object_plates(project);
    for (size_t o = 0; o < project.model().objects.size(); ++o) {
        size_t g = 0;
        if (o < plate_of.size() && plate_of[o].has_value() && *plate_of[o] < group_of_plate.size())
            g = std::min(group_of_plate[*plate_of[o]], group_containers.size() - 1);
        objects[g].push_back(project.model().objects[o]);
    }

    for (size_t g = 0; g < group_containers.size(); ++g) {
        Domain::ConfigContainer& config_container = *group_containers[g];
        if (config_container.print_technology() != Domain::PrinterTechnology::FFF)
            continue;
        std::vector<bool> used(file_colors.size(), false);
        for (const ModelObject* object : objects[g])
            if (object != nullptr)
                mark_object_used(*object, used);

        const size_t slot_count = std::max<size_t>(
            static_cast<size_t>(std::max<int>(config_container.selected_preset().hw_config.material_slot_count(), 0)),
            1
        );
        const Format::ColorImport::ExtruderPlan plan =
            Format::ColorImport::plan_extruders(file_colors, used, slot_count);
        if (plan.extruder_colors.empty())
            continue;
        if (ConfigItem* item = config_container.project_settings().items.find("extruder_colour")) {
            std::vector<std::string> colors = item->get<std::vector<std::string>>();
            colors.resize(std::max(colors.size(), plan.extruder_colors.size()));
            for (size_t i = 0; i < plan.extruder_colors.size(); ++i)
                colors[i] = Format::ColorImport::to_hex(plan.extruder_colors[i]);
            item->set(colors);
        }
        remap_objects_extruders(objects[g], plan.extruder_of_file_color);
    }
}

std::string file_print_preset_name(const boost::filesystem::path& path)
{
    std::string stem = path.stem().string();
    for (char& ch : stem)
        if (std::string_view{"/\\:*?\"<>|"}.find(ch) != std::string_view::npos || static_cast<unsigned char>(ch) < 32)
            ch = '-';
    constexpr size_t max_length = 40;
    if (stem.size() > max_length) {
        // Cut on a UTF-8 character boundary.
        size_t cut = max_length;
        while (cut > 0 && (static_cast<unsigned char>(stem[cut]) & 0xC0) == 0x80)
            --cut;
        stem = stem.substr(0, cut) + "…";
    }
    return "3MF · " + stem;
}

std::vector<PlacedPlateInstance> place_imported_plates(
    Domain::Project& project,
    const std::vector<Domain::ConfigContainer*>& container_of_plate
)
{
    std::vector<PlacedPlateInstance> placed;
    if (!project.imported_plates().has_value())
        return placed;
    const Domain::ImportedPlates plates = std::move(*project.imported_plates());
    project.imported_plates().reset();
    if (plates.instances.empty() || container_of_plate.size() != plates.instances.size())
        return placed;
    // Only fresh printer groups with their single bed: never rearrange beds the user already has.
    std::map<Domain::ConfigContainer*, size_t> beds_used;
    for (Domain::ConfigContainer* container : container_of_plate) {
        if (container == nullptr || container->bed_instances().size() != 1)
            return placed;
        beds_used[container] = 0;
    }

    auto& objects = project.model().objects;
    size_t extra_beds = 0; // beds added for objects which do not fit their plate's bed
    for (size_t p = 0; p < plates.instances.size(); ++p) {
        Domain::ConfigContainer& config_container = *container_of_plate[p];
        const auto& bed_box    = config_container.bed().contour_aabb();
        const Vec2d bed_size   = bed_box.max - bed_box.min;
        const Vec2d bed_center = 0.5 * (bed_box.min + bed_box.max);
        // Beds far apart while loading; the scene lays them out afterwards and moves every
        // instance with its bed.
        const double stride = 3. * std::max(bed_size.x(), bed_size.y()) + 1000.;

        if (beds_used[&config_container]++ > 0)
            config_container.add_bed_instance();
        Domain::BedInstance& bed = *config_container.bed_instances().back();
        const Vec2d bed_offset(static_cast<double>(p) * stride, 0.);
        bed.transformation.set_offset(Domain::Vec3d(bed_offset.x(), bed_offset.y(), 0.));

        std::vector<Domain::ModelInstance*> instances;
        for (const auto& [o, i] : plates.instances[p])
            if (o < objects.size() && i < objects[o]->instances.size())
                instances.push_back(objects[o]->instances[i]);
        if (instances.empty())
            continue;

        // Footprint of the plate in model coordinates.
        Vec2d box_min(std::numeric_limits<double>::max(), std::numeric_limits<double>::max());
        Vec2d box_max = -box_min;
        for (Domain::ModelInstance* instance : instances) {
            const Domain::BoundingBox3d b = Algorithms::ModelObject::instance_bounding_box(
                *instance->get_object(), *instance
            );
            box_min = box_min.cwiseMin(Vec2d(b.min.x(), b.min.y()));
            box_max = box_max.cwiseMax(Vec2d(b.max.x(), b.max.y()));
        }

        // Same place as on the plate of the other slicer; without the plate origin, centered.
        Vec2d shift = bed_center - 0.5 * (box_min + box_max);
        if (const auto& origin = p < plates.origins.size() ? plates.origins[p] : std::nullopt)
            shift = Vec2d(-(*origin)[0], -(*origin)[1]);

        // ColorSlicer: the bed of the printer can be smaller than the plate. The objects which fit
        // keep their place; the others go together to a new bed, keeping their places relative to
        // each other (and their rotation: seams and other settings depend on it).
        constexpr double EPS = 0.5;
        auto inside = [&](const Domain::BoundingBox3d& b, const Vec2d& by)
        {
            return b.min.x() + by.x() >= bed_box.min.x() - EPS && b.min.y() + by.y() >= bed_box.min.y() - EPS
                && b.max.x() + by.x() <= bed_box.max.x() + EPS && b.max.y() + by.y() <= bed_box.max.y() + EPS;
        };
        std::vector<Domain::ModelInstance*> overflow;
        for (Domain::ModelInstance* instance : instances) {
            const Domain::BoundingBox3d b = Algorithms::ModelObject::instance_bounding_box(
                *instance->get_object(), *instance
            );
            if (!inside(b, shift)) {
                overflow.push_back(instance);
                continue;
            }
            const Domain::Vec3d offset = instance->get_offset();
            instance->set_offset(Domain::Vec3d(
                offset.x() + shift.x() + bed_offset.x(),
                offset.y() + shift.y() + bed_offset.y(),
                offset.z()
            ));
            placed.push_back(
                {Domain::ElementRef{instance->get_object()->id().id, instance->id().id},
                 Domain::BedRef{config_container.id().id, bed.id().id}}
            );
        }
        if (overflow.empty())
            continue;

        config_container.add_bed_instance();
        Domain::BedInstance& extra_bed = *config_container.bed_instances().back();
        const Vec2d extra_offset(static_cast<double>(plates.instances.size() + extra_beds++) * stride, 0.);
        extra_bed.transformation.set_offset(Domain::Vec3d(extra_offset.x(), extra_offset.y(), 0.));

        Vec2d over_min(std::numeric_limits<double>::max(), std::numeric_limits<double>::max());
        Vec2d over_max = -over_min;
        for (Domain::ModelInstance* instance : overflow) {
            const Domain::BoundingBox3d b = Algorithms::ModelObject::instance_bounding_box(
                *instance->get_object(), *instance
            );
            over_min = over_min.cwiseMin(Vec2d(b.min.x(), b.min.y()));
            over_max = over_max.cwiseMax(Vec2d(b.max.x(), b.max.y()));
        }
        // The group as near its place as the bed allows (its place when it fits there already),
        // centered when it is larger than the bed: arranging then sorts it out after loading.
        Vec2d over_shift = shift;
        const Vec2d group_size = over_max - over_min;
        for (int axis = 0; axis < 2; ++axis) {
            const double lo = over_min[axis] + over_shift[axis];
            const double hi = over_max[axis] + over_shift[axis];
            if (group_size[axis] > bed_size[axis])
                over_shift[axis] = bed_center[axis] - 0.5 * (over_min[axis] + over_max[axis]);
            else if (lo < bed_box.min[axis])
                over_shift[axis] += bed_box.min[axis] - lo;
            else if (hi > bed_box.max[axis])
                over_shift[axis] -= hi - bed_box.max[axis];
        }
        for (Domain::ModelInstance* instance : overflow) {
            const Domain::Vec3d offset = instance->get_offset();
            instance->set_offset(Domain::Vec3d(
                offset.x() + over_shift.x() + extra_offset.x(),
                offset.y() + over_shift.y() + extra_offset.y(),
                offset.z()
            ));
            placed.push_back(
                {Domain::ElementRef{instance->get_object()->id().id, instance->id().id},
                 Domain::BedRef{config_container.id().id, extra_bed.id().id}}
            );
        }
        SPDLOG_INFO("Plate {}: {} objects larger than the bed moved to a new bed", p + 1, overflow.size());
    }
    return placed;
}

std::vector<std::string> apply_imported_colors_to_loaded(
    Domain::Project& project,
    Domain::ConfigContainer& config_container,
    const std::vector<std::string>& loaded_hex_colors
)
{
    // The colors of the file become the colors of the extruders, as without a printer...
    apply_imported_colors(project, config_container);

    const bool any_loaded = std::ranges::any_of(loaded_hex_colors, [](const std::string& c) { return !c.empty(); });
    ConfigItem* item = config_container.project_settings().items.find("extruder_colour");
    if (!any_loaded || item == nullptr || config_container.print_technology() != Domain::PrinterTechnology::FFF)
        return {};

    // ...then they are arranged around the filaments loaded in the printer (see ColorImport::plan_slots()).
    const std::vector<std::string> hex = item->get<std::vector<std::string>>();
    const size_t slot_count            = hex.size();
    std::vector<Format::ColorImport::Rgba> current(slot_count);
    std::vector<std::optional<Format::ColorImport::Rgba>> loaded(slot_count);
    for (size_t i = 0; i < slot_count; ++i) {
        current[i] = Format::ColorImport::parse_color(hex[i]).value_or(Format::ColorImport::Rgba{});
        if (i < loaded_hex_colors.size() && !loaded_hex_colors[i].empty())
            loaded[i] = Format::ColorImport::parse_color(loaded_hex_colors[i]);
    }
    const Format::ColorImport::SlotPlan plan =
        Format::ColorImport::plan_slots(current, used_extruders(project.model(), slot_count), loaded);

    remap_model_extruders(project.model(), plan.new_slot_of_old);
    std::vector<std::string> colors;
    for (const auto& c : plan.slot_colors)
        colors.push_back(Format::ColorImport::to_hex(c));
    item->set(colors);

    std::vector<std::string> messages;
    if (!plan.to_load.empty()) {
        std::string list;
        for (const size_t j : plan.to_load)
            list += (list.empty() ? "" : ", ") + fmt::format("{} {}", j + 1, colors[j]);
        // TRN ColorSlicer notification. {} is a list like "5 #FFFFFF, 7 #FEC600" (extruder and color).
        messages.push_back(fmt::format(fmt::runtime(Biz::_u8L("Load these filaments: {}.")), list));
    }
    for (const size_t i : plan.merged) {
        messages.push_back(fmt::format(
            // TRN ColorSlicer. 1st {} color, 2nd {} extruder number, 3rd {} its color, all as #RRGGBB.
            fmt::runtime(Biz::_u8L("{} does not fit: it would print with extruder {} ({}).")),
            Format::ColorImport::to_hex(current[i]),
            plan.new_slot_of_old[i],
            colors[plan.new_slot_of_old[i] - 1]
        ));
    }
    return messages;
}

namespace {
std::optional<ModelVolume::Source> volume_source_from_file_data(const ImportedFileData& file_data)
{
    if (file_data.file_path.empty()) {
        return std::nullopt;
    }

    return ModelVolume::Source{
        .input_file               = file_data.file_path.string(),
        .object_idx               = 0,
        .volume_idx               = 0,
        .is_converted_from_inches = file_data.is_converted_from_inches,
        .is_converted_from_meters = file_data.is_converted_from_meters
    };
}

void forget_source_paths(ImportedFileData& file_data)
{
    file_data.file_path.clear();
    if (!file_data.model) {
        return;
    }
    for (Domain::ModelObject* object : file_data.model->objects) {
        object->input_file.clear();
        for (Domain::ModelVolume* volume : object->volumes) {
            volume->source.input_file.clear();
            if (volume->emboss_shape && volume->emboss_shape->svg_file) {
                volume->emboss_shape->svg_file->path.clear();
            }
        }
    }
}
} // namespace

ImportToSceneResult add_imported_files_to_scene(
    std::vector<ImportedFileData> data,
    Scene::SceneInteractor& scene_interactor,
    const Domain::Vec2d& bed_center,
    const ImportOptions& options
)
{
    ImportToSceneResult result;
    ElementRefs& added_instances = result.instances;
    for (Biz::FileLoadingLogic::ImportedFileData& file_data : data) {
        result.geometry_only_3mf |= file_data.geometry_only_3mf;
        if (options.temporary_sources) {
            forget_source_paths(file_data);
        }

        Domain::BoundingBox3d bbox;
        ElementRefs new_instances;
        using namespace Biz::Algorithms;
        if (file_data.mesh) {
            bbox          = file_data.mesh->bounding_box();
            new_instances = scene_interactor.new_object_from_mesh(
                std::move(file_data.mesh.value()),
                file_data.file_name,
                volume_source_from_file_data(file_data)
            );
        } else if (file_data.model) {
            Domain::Model& model = file_data.model.value();
            if (model.objects.size() == 1 && model.objects.front()->instances.empty()) {
                Domain::ModelObject* multi_part_object = model.objects.front();
                // add a default instance and center object around origin
                Biz::Algorithms::ModelObject::center_around_origin(*multi_part_object);
                multi_part_object->add_instance();
                bbox = ModelObject::raw_bounding_box(*multi_part_object);
            } else {
                for (const Domain::ModelObject* object : model.objects) {
                    Domain::BoundingBox3d bb = ModelObject::bounding_box_exact(*object);
                    bbox                     = BoundingBox::merge(bbox, bb);
                }
            }

            new_instances = scene_interactor.add_new_objects(model.objects);
        }

        ASSERT(bbox.defined);
        Transform3d xform = Transform3d::Identity();
        xform.translate(-BoundingBox::center(bbox));
        xform.translate(Vec3d(0., 0., BoundingBox::sizes(bbox).z() / 2.));
        xform.translate(Vec3d{bed_center.x(), bed_center.y(), 0});
        scene_interactor.transform_selection(xform.matrix());

        added_instances.insert(added_instances.end(), new_instances.begin(), new_instances.end());
    }

    return result;
}

Domain::ElementRefs add_imported_volumes_to_selected_object(
    std::vector<ImportedFileData> data,
    const Domain::ModelVolumeType& volume_type,
    Scene::SceneInteractor& scene_interactor
)
{
    ElementRefs added_volumes;
    const auto append = [&added_volumes](const ElementRefs& volumes)
    { added_volumes.insert(added_volumes.end(), volumes.begin(), volumes.end()); };

    for (Biz::FileLoadingLogic::ImportedFileData& file_data : data) {
        if (file_data.mesh) {
            append(scene_interactor.add_volume_from_mesh(
                std::move(file_data.mesh.value()),
                volume_type,
                file_data.file_name,
                SquareMatrix4d::Identity(),
                volume_source_from_file_data(file_data)
            ));
        } else if (file_data.model) {
            Domain::Model& model = file_data.model.value();
            if (model.objects.size() == 1 &&
                model.objects.front()->volumes.size() == 1) {
                // Model conatin only one object with one volume(e.g. svg import)
                // Use volume not only TriangleMesh
                Domain::ModelVolume& volume_loaded = *model.objects.front()->volumes.front();
                volume_loaded.set_type(volume_type);
                volume_loaded.name = file_data.file_name;
                append(scene_interactor.add_volume_into_selected_object(volume_loaded));
                continue;
            }
            // Convert objects from the model into separate meshes and add them for selected object
            TriangleMesh mesh;
            for (const ModelObject* object : model.objects) {
                mesh.merge(Biz::Algorithms::ModelObject::mesh(*object));
            }
            append(
                scene_interactor
                    .add_volume_from_mesh(std::move(mesh), volume_type, file_data.file_name)
            );
        }
    }

    return added_volumes;
}

tl::expected<Domain::Model, std::string>
read_model_from_file(const std::string& input_file, IMessageDialogProvider* dialog_provider)
{
    const boost::filesystem::path input_file_path = boost::filesystem::path(input_file);
    std::optional<StepImportSettings> step_settings{load_step_import_settings()};
    tl::expected<ImportedFileData, FileLoadError> processed_file = read_and_process_file(
        input_file_path,
        1,
        dialog_provider,
        step_settings ? &*step_settings : nullptr
    );
    if (step_settings) {
        store_step_import_settings(*step_settings);
    }
    if (!processed_file) {
        const FileLoadError& error = processed_file.error();
        // Convert FileLoadError back to string for the public API
        // If user cancelled, provide a meaningful message
        if (error.user_cancelled) {
            return tl::make_unexpected(_u8L("File loading cancelled by user"));
        }
        return tl::make_unexpected(error.message);
    }

    Domain::Model model;
    if (processed_file.value().model.has_value()) {
        model = std::move(processed_file.value().model.value());
        // ColorSlicer: the only color of a file is no choice of an extruder, the print settings make it.
        if (processed_file.value().file_colors.size() == 1) {
            remap_model_extruders(model, {0});
        }
        model.add_default_instances();
    } else if (processed_file.value().mesh.has_value()) {
        ModelObject* new_object = model.add_object();
        new_object->name        = input_file_path.filename().string();
        new_object->input_file  = input_file_path.string();
        ModelVolume* new_volume =
            Algorithms::ModelObject::add_volume(new_object, processed_file.value().mesh.value());
        new_volume->name   = input_file_path.filename().string();
        new_volume->source = volume_source_from_file_data(processed_file.value()).value();
        model.add_default_instances();
    } else {
        return tl::make_unexpected(_u8L("There is no data for either the mesh or the model."));
    }

    return model;
}

void apply_unit_conversion_from_source(TriangleMesh& mesh, const ModelVolume::Source& source)
{
    if (source.is_converted_from_meters) {
        convert_from_meters(mesh);
    } else if (source.is_converted_from_inches) {
        convert_from_imperial_units(mesh);
    }
}

const std::vector<std::string>& get_import_extensions()
{
    static const std::vector<std::string> extensions = {
        ".3mf",
        ".stl",
        ".obj",
        ".svg",
        ".step", ".stp"
    };
    return extensions;
}

bool is_project_file(const std::string& input_file)
{
    return boost::algorithm::iends_with(input_file, ".3mf");
}

bool is_supported_file(const std::string& input_file)
{
    for (const std::string& ext : get_import_extensions()) {
        if (boost::algorithm::iends_with(input_file, ext))
            return true;
    }
    return false;
}

bool is_archive_file(const std::string& input_file)
{
    return boost::algorithm::iends_with(input_file, ".zip");
}

} // namespace Slic3r::Biz::FileLoadingLogic
