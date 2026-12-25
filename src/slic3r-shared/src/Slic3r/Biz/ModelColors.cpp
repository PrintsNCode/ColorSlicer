#include "Slic3r/Biz/ModelColors.hpp"

#include "Slic3r/Biz/Algorithms/VirtualExtruder.hpp"
#include "Slic3r/Biz/ExtruderInteractor.hpp"
#include "Slic3r/Biz/FileLoadingLogic.hpp"
#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"
#include "Slic3r/Biz/IUndoProvider.hpp"
#include "Slic3r/Biz/Preset/PresetInteractor.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Biz/ProjectSettingsInteractor.hpp"
#include "Slic3r/Domain/ConfigContainer.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/Domain/ModelInstance.hpp"
#include "Slic3r/Domain/ModelObject.hpp"
#include "Slic3r/Domain/Project.hpp"
#include "Slic3r/Log.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <variant>

namespace Slic3r::Biz::ModelColors {

namespace CI = Format::ColorImport;
using Domain::ConfigBox;
using Domain::ConfigContainer;
using Domain::ConfigItem;
using Domain::ModelInstance;
using Domain::ModelObject;
using Domain::ModelVolume;
using Domain::Project;
using Domain::SelectionId;

namespace {

/// Print settings which print an object without an extruder.
constexpr std::array<const char*, 3>
    DEFAULT_FEATURES{"perimeter_extruder", "infill_extruder", "solid_infill_extruder"};

bool is_default_feature(const std::string& key)
{
    return std::ranges::find(DEFAULT_FEATURES, key) != DEFAULT_FEATURES.end();
}

/// The extruder of the infill, of the supports...
bool is_feature_extruder(const ConfigItem& item)
{
    return item.def().option_group
        == Domain::ConfigItemDef::OptionGroup::Print_MultiMaterial_ExtruderAssignment;
}

size_t extruder_count(const ConfigContainer& config_container)
{
    return config_container.print_technology() == Domain::PrinterTechnology::FFF ?
        config_container.selected_preset().hw_config.material_slot_count() :
        0;
}

int own_extruder(const ModelObject& object)
{
    const ConfigItem* item = object.object_settings.items.find("extruder");
    return item != nullptr ? item->get<int>() : 0;
}

/// Some part of the object has no extruder of its own.
bool prints_with_object_extruder(const ModelObject& object)
{
    const auto has_none = [](const ModelVolume* volume)
    {
        const std::optional<ConfigItem> item = volume->volume_settings.overrides.get("extruder");
        return volume->is_model_part() && (!item.has_value() || item->get<int>() <= 0);
    };
    return std::ranges::any_of(object.volumes, has_none);
}

bool prints_with_print_settings(const ModelObject& object)
{
    return own_extruder(object) <= 0 && prints_with_object_extruder(object);
}

/// Extruders and color mixes, 1-based.
using ExtruderIds = std::set<unsigned int>;

void add_extruder(const ConfigItem& item, ExtruderIds& ids)
{
    if (const int extruder = item.get<int>(); extruder > 0) {
        ids.insert(static_cast<unsigned int>(extruder));
    }
}

/// @param with_own False when nothing is printed with the "extruder" of the settings.
void add_extruders(const ConfigBox& settings, ExtruderIds& ids, bool with_own = true)
{
    const auto add = [&ids, with_own](const ConfigItem& item)
    {
        if (is_feature_extruder(item) || (with_own && item.name() == "extruder")) {
            add_extruder(item, ids);
        }
    };
    std::ranges::for_each(settings.items.all_items(), add);
    for (const ConfigItem& item : settings.overrides.overridden_items()) {
        add(item);
    }
}

/// Whatever is assigned to the object and to its parts, or painted on them.
void add_extruders(const ModelObject& object, ExtruderIds& ids)
{
    add_extruders(object.object_settings, ids, prints_with_object_extruder(object));
    for (const ModelVolume* volume : object.volumes) {
        if (!volume->is_model_part() && !volume->is_modifier()) {
            continue;
        }
        add_extruders(volume->volume_settings, ids);
        const std::vector<bool>& painted = volume->mm_segmentation_facets.get_data().used_states;
        for (size_t state = 1; state < painted.size(); ++state) {
            if (painted[state]) {
                ids.insert(static_cast<unsigned int>(state));
            }
        }
    }
    for (const auto& [range, settings] : object.layer_config_ranges) {
        add_extruders(settings, ids);
    }
}

/// One flag per extruder, a mix sets the ones of its colors.
std::vector<bool> to_flags(const ExtruderIds& ids, const ConfigContainer& config_container)
{
    std::vector<bool> result(extruder_count(config_container));
    const std::vector<unsigned int> extruders =
        Algorithms::VirtualExtruder::expand_virtual_extruders_1based(
            std::vector<unsigned int>(ids.begin(), ids.end()),
            config_container.virtual_extruders()
        );
    for (const unsigned int extruder : extruders) {
        if (extruder > 0 && extruder <= result.size()) {
            result[extruder - 1] = true;
        }
    }
    return result;
}

/// Objects with an instance in the printer group or on no bed, as ExtruderInteractor::find_usages().
std::vector<ModelObject*> all_objects(Project& project, SelectionId config_container_id)
{
    std::vector<ModelObject*> objects;
    for (ModelObject* object : project.model().objects) {
        const bool is_here = std::ranges::any_of(
            object->instances,
            [config_container_id](const ModelInstance* instance)
            {
                const Domain::BedRef& bed = instance->get_last_bed();
                return bed == Domain::BedRef{} || bed.config_container_id == config_container_id;
            }
        );
        if (is_here) {
            objects.push_back(object);
        }
    }
    return objects;
}

/// The extruder of the print settings, none when they print one object with several extruders.
std::optional<unsigned int> default_extruder(const ConfigContainer& config_container)
{
    const Domain::ConfigItems& print = config_container.selected_preset().print.config_box().items;
    const int extruder               = print.opt(DEFAULT_FEATURES.front()).get<int>();
    const bool is_single             = std::ranges::all_of(
        DEFAULT_FEATURES,
        [&](const char* key) { return print.opt(key).get<int>() == extruder; }
    );
    return is_single && extruder > 0 ?
        std::optional{static_cast<unsigned int>(extruder)} :
        std::nullopt;
}

void drop_colors(FileLoadingLogic::ImportedFileData& file)
{
    if (file.model.has_value()) {
        FileLoadingLogic::
            remap_model_extruders(*file.model, std::vector<unsigned>(file.file_colors.size(), 0));
    }
}

/// @return True when some color got an extruder.
bool assign(
    ProjectInteractor& project_interactor,
    const std::vector<FileLoadingLogic::ImportedFileData*>& files
)
{
    const SelectionId project_id            = project_interactor.selected_project_id();
    const SelectionId config_container_id   = project_interactor.selected_config_container_id();
    const ConfigContainer& config_container = project_interactor.selected_config_container();
    const size_t slot_count                 = extruder_count(config_container);
    if (slot_count == 0) {
        std::ranges::for_each(files, [](auto* file) { drop_colors(*file); });
        return false;
    }
    const Preset::PresetInteractor& presets      = project_interactor.preset_interactor();
    const Domain::Preset::SelectedPreset& preset = config_container.selected_preset();
    std::vector<std::string> colors =
        config_container.project_settings()
            .items.opt("extruder_colour")
            .get<std::vector<std::string>>();
    colors.resize(slot_count);

    std::vector<bool> enabled(slot_count);
    for (size_t slot = 0; slot < slot_count; ++slot) {
        enabled[slot] = preset.is_extruder_enabled(slot);
    }
    // The colors of the extruders in use stay. An empty project gets the ones of the files, as when a
    // file is opened, the extruders which are on go first.
    const bool is_empty = project_interactor.selected_project().model().objects.empty();
    const std::vector<bool> printing =
        printing_extruders(project_interactor.selected_project(), config_container);
    const std::vector<bool> available =
        combine_extruders(presets, {enabled, printing, std::vector<bool>(slot_count, true)});
    std::vector<std::optional<CI::Rgba>> used(slot_count);
    std::vector<size_t> free_slots;
    for (size_t slot = 0; slot < slot_count; ++slot) {
        if (printing[slot] || (enabled[slot] && !is_empty)) {
            used[slot] = CI::parse_color(colors[slot]).value_or(CI::Rgba{});
        } else if (available[slot]) {
            free_slots.push_back(slot);
        }
    }
    std::ranges::stable_partition(free_slots, [&enabled](size_t slot) { return enabled[slot]; });

    // CAD tools write a color into every file: a single one says nothing the extruder of the model doesn't.
    std::set<std::string> file_colors;
    for (const FileLoadingLogic::ImportedFileData* file : files) {
        for (const CI::Rgba& color : file->file_colors) {
            file_colors.insert(CI::to_hex(color));
        }
    }
    const bool only_similar = file_colors.size() == 1;

    ExtruderIds needed;
    bool has_colors     = false;
    bool has_new_colors = false;
    for (FileLoadingLogic::ImportedFileData* file : files) {
        if (!file->model.has_value()) {
            continue;
        }
        if (!file->file_colors.empty()) {
            const CI::AddedColorsPlan plan = CI::plan_added_colors(
                file->file_colors,
                file->file_colors_used,
                used,
                free_slots,
                only_similar
            );
            FileLoadingLogic::remap_model_extruders(*file->model, plan.extruder_of_file_color);
            has_colors = has_colors
                || std::ranges::
                    any_of(plan.extruder_of_file_color, [](unsigned e) { return e > 0; });
            for (const auto& [slot, color] : plan.taken) {
                used[slot]   = color;
                colors[slot] = CI::to_hex(color);
                std::erase(free_slots, slot);
                has_new_colors = true;
                SPDLOG_INFO(
                    "{}: extruder {} gets the color {}",
                    file->file_name,
                    slot + 1,
                    colors[slot]
                );
            }
        }
        for (const ModelObject* object : file->model->objects) {
            add_extruders(*object, needed);
        }
    }

    if (has_new_colors) {
        project_interactor.undo_provider().before_colors_change();
    }
    enable_extruders(project_interactor, {enabled, to_flags(needed, config_container)});
    if (has_new_colors) {
        project_interactor.project_settings_interactor()
            .set_colors_from_connect(project_id, config_container_id, colors);
    }
    return has_colors;
}

} // namespace

std::vector<ModelObject*> own_objects(Project& project, SelectionId config_container_id)
{
    std::vector<ModelObject*> objects;
    for (ModelObject* object : project.model().objects) {
        if (object == nullptr) {
            continue;
        }
        const auto is_here = [config_container_id](const ModelInstance* instance)
        { return instance->get_last_bed().config_container_id == config_container_id; };
        if (project.config_containers().size() == 1
            || (!object->instances.empty() && std::ranges::all_of(object->instances, is_here)))
        {
            objects.push_back(object);
        } else if (std::ranges::any_of(object->instances, is_here)) {
            SPDLOG_INFO(
                "Object '{}' is in several printer groups, its extruders stay",
                object->name
            );
        }
    }
    return objects;
}

std::vector<bool> printing_extruders(
    const ConfigContainer& config_container,
    const std::vector<ModelObject*>& objects
)
{
    if (objects.empty()) {
        return std::vector<bool>(extruder_count(config_container));
    }
    ExtruderIds ids;
    for (const ModelObject* object : objects) {
        add_extruders(*object, ids);
    }

    const Domain::Preset::SelectedPreset& preset = config_container.selected_preset();
    const bool uses_print_settings               = std::ranges::any_of(
        objects,
        [](const ModelObject* object) { return prints_with_print_settings(*object); }
    );
    for (const ConfigItem& item : preset.print.config_box().items.all_items()) {
        if (is_feature_extruder(item) && (uses_print_settings || !is_default_feature(item.name())))
        {
            add_extruder(item, ids);
        }
    }
    if (const auto* macros = std::get_if<Domain::MacroOverridesMapFDM>(&preset.macro_overrides)) {
        for (const Domain::MacroOverridesLayerFDM& layer : *macros | std::views::values) {
            add_extruders(layer.overrides, ids);
        }
    }

    for (const std::unique_ptr<Domain::BedInstance>& bed : config_container.bed_instances()) {
        if (!bed->custom_gcode.has_value()) {
            continue;
        }
        for (const Domain::CustomGCode::Item& item : bed->custom_gcode->gcodes) {
            using Domain::CustomGCode::Type;
            if ((item.type == Type::ToolChange || item.type == Type::ColorChange)
                && item.extruder > 0)
            {
                ids.insert(static_cast<unsigned int>(item.extruder));
            }
        }
    }
    return to_flags(ids, config_container);
}

std::vector<bool> printing_extruders(Project& project, const ConfigContainer& config_container)
{
    return printing_extruders(config_container, all_objects(project, config_container.id().id));
}

void move_to_extruders(
    ProjectInteractor& project_interactor,
    SelectionId project_id,
    SelectionId config_container_id,
    const ExtruderTargets& targets
)
{
    Project& project                        = project_interactor.project(project_id);
    const ConfigContainer& config_container = *project.find_config_container(config_container_id);
    const std::vector<ModelObject*> objects = own_objects(project, config_container_id);

    const std::optional<unsigned int> print_extruder = default_extruder(config_container);
    std::set<size_t> object_ids;
    for (ModelObject* object : objects) {
        object_ids.insert(object->id().id);
        if (print_extruder.has_value()
            && targets.contains(*print_extruder)
            && own_extruder(*object) <= 0)
        {
            object->object_settings.items.opt("extruder").set(static_cast<int>(*print_extruder));
        }
    }

    ExtruderInteractor& extruders     = project_interactor.extruder_interactor();
    std::vector<ExtruderUsage> usages = extruders.find_usages(
        project_id,
        config_container_id,
        std::vector<bool>(extruder_count(config_container))
    );
    if (config_container.virtual_extruders().empty()) {
        // Nothing else changes. A mix which loses a color is in the usage of any of its extruders.
        std::erase_if(
            usages,
            [&targets](const ExtruderUsage& usage) { return !targets.contains(usage.extruder_id); }
        );
    }
    const auto is_elsewhere = [&object_ids](const auto& ref)
    { return !object_ids.contains(ref.object_id); };
    for (ExtruderUsage& usage : usages) {
        if (print_extruder.has_value()) {
            std::erase_if(usage.features, is_default_feature);
        }
        std::erase_if(usage.objects, is_elsewhere);
        std::erase_if(usage.height_ranges, is_elsewhere);
        std::erase_if(usage.painted_volumes, is_elsewhere);
    }
    extruders.remap_extruders(project_id, config_container_id, usages, targets);
}

std::vector<bool> combine_extruders(
    const Preset::PresetInteractor& preset_interactor,
    std::initializer_list<std::vector<bool>> lists
)
{
    std::vector<bool> result;
    for (const std::vector<bool>& list : lists) {
        result.resize(std::max(result.size(), list.size()));
        for (size_t slot = 0; slot < list.size(); ++slot) {
            if (list[slot] && !result[slot]) {
                result[slot] = true;
                result[slot] = preset_interactor.has_common_print_preset(result);
            }
        }
    }
    return result;
}

std::vector<bool> most_combined_extruders(
    const Preset::PresetInteractor& preset_interactor,
    const std::vector<bool>& wanted
)
{
    if (std::ranges::none_of(wanted, std::identity{})
        || preset_interactor.has_common_print_preset(wanted))
    {
        return wanted;
    }
    std::vector<bool> result(wanted.size());
    for (size_t slot = 0; slot < wanted.size(); ++slot) {
        if (!wanted[slot]) {
            continue;
        }
        std::vector<bool> first(wanted.size());
        first[slot]                = true;
        std::vector<bool> combined = combine_extruders(preset_interactor, {first, wanted});
        if (std::ranges::count(combined, true) > std::ranges::count(result, true)) {
            result = std::move(combined);
        }
    }
    return result;
}

std::vector<bool> enable_extruders(
    ProjectInteractor& project_interactor,
    std::initializer_list<std::vector<bool>> lists
)
{
    const std::vector<bool> enabled =
        combine_extruders(project_interactor.preset_interactor(), lists);
    const Domain::Preset::SelectedPreset& preset =
        project_interactor.selected_config_container().selected_preset();
    bool is_changed = false;
    for (size_t slot = 0; slot < enabled.size(); ++slot) {
        is_changed = is_changed || enabled[slot] != preset.is_extruder_enabled(slot);
    }
    if (is_changed && std::ranges::any_of(enabled, std::identity{})) {
        project_interactor.extruder_interactor().merge_extruders(
            project_interactor.selected_project_id(),
            project_interactor.selected_config_container_id(),
            {},
            enabled
        );
    }
    return enabled;
}

bool assign_extruders(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData>& files
)
{
    std::vector<FileLoadingLogic::ImportedFileData*> objects;
    for (FileLoadingLogic::ImportedFileData& file : files) {
        objects.push_back(&file);
    }
    return assign(project_interactor, objects);
}

void assign_part_extruders(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData>& files,
    Domain::ModelVolumeType type
)
{
    std::vector<FileLoadingLogic::ImportedFileData*> parts;
    for (FileLoadingLogic::ImportedFileData& file : files) {
        const bool has_one_volume = file.model.has_value()
            && file.model->objects.size() == 1
            && file.model->objects.front()->volumes.size() == 1;
        if (!has_one_volume) {
            continue;
        }
        if (type == Domain::ModelVolumeType::MODEL_PART) {
            parts.push_back(&file);
        } else {
            drop_colors(file);
        }
    }
    assign(project_interactor, parts);
}

} // namespace Slic3r::Biz::ModelColors
