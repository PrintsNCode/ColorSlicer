#include "Slic3r/Biz/ProjectFileColors.hpp"

#include "Slic3r/Biz/Algorithms/ModelObject.hpp"
#include "Slic3r/Biz/Algorithms/VirtualExtruder.hpp"
#include "Slic3r/Biz/FileLoadingLogic.hpp"
#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"
#include "Slic3r/Biz/Format/ResultLoad3mf.hpp"
#include "Slic3r/Biz/ModelColors.hpp"
#include "Slic3r/Domain/ConfigContainer.hpp"
#include "Slic3r/Domain/ConfigPack.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/Domain/ModelInstance.hpp"
#include "Slic3r/Domain/ModelObject.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace Slic3r::Biz::ProjectFileColors {

namespace CI = Format::ColorImport;
using Domain::ConfigPackFDM;
using Domain::ModelObject;

namespace {

/// The color of an extruder without one, as PrusaSlicer 2 shows it.
constexpr CI::Rgba NO_COLOR{255, 128, 0, 255};

struct PrinterGroup
{
    std::vector<CI::Rgba> colors; ///< Of the extruders, then of the color mixes.
    int default_extruder{1}; ///< Prints the objects without an extruder.
    std::vector<ModelObject*> objects;
};

/// @param own The colors picked for the extruders, @param filaments the ones of their filament presets.
std::vector<CI::Rgba> extruder_colors(
    const std::vector<std::string>& own,
    const std::vector<std::string>& filaments,
    const Domain::VirtualExtruders& mixes
)
{
    std::vector<std::string> texts;
    std::vector<CI::Rgba> colors;
    for (size_t i = 0; i < std::max(own.size(), filaments.size()); ++i) {
        std::optional<CI::Rgba> color = i < own.size() ? CI::parse_color(own[i]) : std::nullopt;
        if (!color.has_value() && i < filaments.size()) {
            color = CI::parse_color(filaments[i]);
        }
        colors.push_back(color.value_or(NO_COLOR));
        texts.push_back(CI::to_hex(colors.back()));
    }
    for (const Domain::VirtualExtruder& mix : mixes) {
        if (mix.id == 0 || mix.id >= Domain::TriangleSelector::TRIANGLE_STATE_TYPE_COUNT) {
            continue;
        }
        std::optional<CI::Rgba> color = CI::parse_color(mix.color.value_or(""));
        if (!color.has_value()) {
            Domain::VirtualExtruderComponents components = mix.components;
            if (mix.gradient.has_value() && !mix.gradient->stops.empty()) {
                components = {{mix.gradient->stops.front().extruder_id, 1.}};
            }
            color = CI::parse_color(
                Algorithms::VirtualExtruder::blend_virtual_extruder_color(components, texts)
            );
        }
        colors.resize(std::max<size_t>(colors.size(), mix.id), NO_COLOR);
        colors[mix.id - 1] = color.value_or(NO_COLOR);
    }
    return colors;
}

std::vector<std::string> picked_colors(const Domain::ProjectSettings& settings)
{
    const Domain::ConfigItem* item = settings.items.find("extruder_colour");
    return item != nullptr ? item->get<std::vector<std::string>>() : std::vector<std::string>{};
}

std::vector<CI::Rgba>
extruder_colors(const ConfigPackFDM& config, const Domain::VirtualExtruders& mixes)
{
    std::vector<std::string> filaments;
    for (const Domain::FilamentSettings& filament : config.filament) {
        const Domain::ConfigItem* item = filament.items.find("filament_colour");
        filaments.push_back(item != nullptr ? item->get<std::string>() : std::string{});
    }
    return extruder_colors(picked_colors(config.project), filaments, mixes);
}

/// Distance to the nearest bed of the printer group, 0 above a bed.
double distance_to_beds(
    const Domain::Vec2d& point,
    const Loaded3MF::ConfigContainerData& data,
    const ConfigPackFDM& config
)
{
    Domain::Vec2d min = Domain::Vec2d::Constant(std::numeric_limits<double>::max());
    Domain::Vec2d max = -min;
    if (const Domain::ConfigItem* shape = config.printer.items.find("bed_shape")) {
        for (const Domain::Vec2d& corner : shape->get<std::vector<Domain::Vec2d>>()) {
            min = min.cwiseMin(corner);
            max = max.cwiseMax(corner);
        }
    }
    if (min.x() > max.x()) {
        min = max = Domain::Vec2d::Zero();
    }
    double distance = std::numeric_limits<double>::max();
    for (const Domain::Vec2d& bed : data.bed_offsets) {
        const Domain::Vec2d nearest = point.cwiseMax(bed + min).cwiseMin(bed + max);
        distance                    = std::min(distance, (point - nearest).norm());
    }
    return distance;
}

Domain::Vec2d place(const ModelObject& object)
{
    if (object.instances.empty()) {
        return Domain::Vec2d::Zero();
    }
    const Domain::BoundingBox3d box =
        Algorithms::ModelObject::instance_bounding_box(object, *object.instances.front());
    return {(box.min.x() + box.max.x()) / 2., (box.min.y() + box.max.y()) / 2.};
}

/// One list for the colors of all the groups. Two extruders of one group keep apart also with the same color.
std::vector<CI::Rgba> join_colors(std::vector<PrinterGroup>& groups)
{
    std::vector<CI::Rgba> joined;
    for (PrinterGroup& group : groups) {
        const std::vector<bool> used = ModelColors::used_states(group.objects, group.colors.size());
        std::vector<unsigned> position(group.colors.size(), 0);
        std::set<size_t> taken;
        for (size_t i = 0; i < group.colors.size(); ++i) {
            if (!used[i]) {
                continue;
            }
            size_t j = 0;
            while (j < joined.size()
                   && (taken.contains(j) || CI::to_hex(joined[j]) != CI::to_hex(group.colors[i])))
            {
                ++j;
            }
            if (j == joined.size()) {
                joined.push_back(group.colors[i]);
            }
            taken.insert(j);
            position[i] = static_cast<unsigned>(j + 1);
        }
        FileLoadingLogic::remap_objects_extruders(group.objects, position);
    }
    return joined;
}

} // namespace

void collect(Loaded3MF& loaded_3mf)
{
    std::vector<PrinterGroup> groups;
    std::vector<const Loaded3MF::ConfigContainerData*> data_of_group;
    for (const Loaded3MF::ConfigContainerData& data : loaded_3mf.config_containers_data) {
        const auto* config = std::get_if<ConfigPackFDM>(&data.config_pack);
        if (config == nullptr) {
            continue;
        }
        PrinterGroup group;
        group.colors = extruder_colors(*config, data.virtual_extruders_config.virtual_extruders);
        if (const auto* item = config->print.items.find("perimeter_extruder")) {
            group.default_extruder = std::max(item->get<int>(), 1);
        }
        if (!group.colors.empty()) {
            groups.push_back(std::move(group));
            data_of_group.push_back(&data);
        }
    }
    if (groups.empty()) {
        return;
    }

    for (ModelObject* object : loaded_3mf.model.objects) {
        size_t nearest = 0;
        if (groups.size() > 1) {
            const Domain::Vec2d point = place(*object);
            double distance           = std::numeric_limits<double>::max();
            for (size_t g = 0; g < groups.size(); ++g) {
                const double d = distance_to_beds(
                    point,
                    *data_of_group[g],
                    std::get<ConfigPackFDM>(data_of_group[g]->config_pack)
                );
                if (d < distance) {
                    distance = d;
                    nearest  = g;
                }
            }
        }
        groups[nearest].objects.push_back(object);
        if (ModelColors::needs_extruder(*object)) {
            object->object_settings.items.opt("extruder").set(groups[nearest].default_extruder);
        }
    }

    if (groups.size() == 1) {
        loaded_3mf.file_colors = groups.front().colors;
    } else {
        loaded_3mf.file_colors = join_colors(groups);
    }
    loaded_3mf.file_colors_used =
        ModelColors::used_states(loaded_3mf.model.objects, loaded_3mf.file_colors.size());
}

std::vector<CI::Rgba> state_colors(const Domain::ConfigContainer& config_container)
{
    return extruder_colors(
        picked_colors(config_container.project_settings()),
        {},
        config_container.virtual_extruders()
    );
}

} // namespace Slic3r::Biz::ProjectFileColors
