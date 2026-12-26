#include "Slic3r/Biz/ModelColors.hpp"

#include "Slic3r/Biz/Algorithms/ModelObject.hpp"
#include "Slic3r/Biz/Algorithms/Point.hpp"
#include "Slic3r/Biz/Algorithms/VirtualExtruder.hpp"
#include "Slic3r/Biz/ExtruderInteractor.hpp"
#include "Slic3r/Biz/FileLoadingLogic.hpp"
#include "Slic3r/Biz/FitToBed.hpp"
#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"
#include "Slic3r/Biz/IUndoProvider.hpp"
#include "Slic3r/Biz/Preset/PresetInteractor.hpp"
#include "Slic3r/Biz/ProjectFileColors.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Biz/ProjectSettingsInteractor.hpp"
#include "Slic3r/Biz/Scene/SceneInteractor.hpp"
#include "Slic3r/Domain/ConfigContainer.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/Domain/ModelInstance.hpp"
#include "Slic3r/Domain/ModelObject.hpp"
#include "Slic3r/Domain/Project.hpp"
#include "Slic3r/Log.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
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

bool needs_own_extruder(const ModelVolume& volume)
{
    const std::optional<ConfigItem> item = volume.volume_settings.overrides.get("extruder");
    return volume.is_model_part() && (!item.has_value() || item->get<int>() <= 0);
}

/// Some part of the object has no extruder of its own.
bool prints_with_object_extruder(const ModelObject& object)
{
    return std::ranges::any_of(
        object.volumes,
        [](const ModelVolume* volume) { return needs_own_extruder(*volume); }
    );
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

std::vector<bool> used_colors(const FileLoadingLogic::ImportedFileData& file)
{
    return file.file_colors_used.empty() && file.model.has_value() ?
        used_states(file.model->objects, file.file_colors.size()) :
        file.file_colors_used;
}

/// Extruders of a printer group while colors are given to them.
struct GroupColors
{
    SelectionId id{Domain::INVALID_ID}; ///< Invalid for a printer group to add.
    std::vector<std::string> colors;
    std::vector<bool> enabled;
    /// Colors a file may share, none for the extruders that are off.
    std::vector<std::optional<CI::Rgba>> shared;
    std::vector<size_t> free_slots; ///< They print nothing, in the order they get a color.
    ExtruderIds needed; ///< Extruders of the added files.
    bool has_new_colors{false};
};

GroupColors group_colors(
    const Preset::PresetInteractor& presets,
    Project& project,
    const ConfigContainer& config_container
)
{
    const size_t slot_count                      = extruder_count(config_container);
    const Domain::Preset::SelectedPreset& preset = config_container.selected_preset();

    GroupColors group;
    group.id = config_container.id().id;
    group.colors =
        config_container.project_settings()
            .items.opt("extruder_colour")
            .get<std::vector<std::string>>();
    group.colors.resize(slot_count);
    for (size_t slot = 0; slot < slot_count; ++slot) {
        group.enabled.push_back(preset.is_extruder_enabled(slot));
    }

    // Without objects the extruders get the colors of the files as they are, as when a file is opened, and
    // the ones which are on go first. Otherwise the ones which are off do, so less of them change.
    const std::vector<ModelObject*> objects = all_objects(project, group.id);
    const bool is_empty                     = objects.empty();
    const std::vector<bool> printing        = printing_extruders(config_container, objects);
    const std::vector<bool> available =
        combine_extruders(presets, {printing, group.enabled, std::vector<bool>(slot_count, true)});
    group.shared.resize(slot_count);
    for (size_t slot = 0; slot < slot_count; ++slot) {
        if (printing[slot] || (group.enabled[slot] && !is_empty)) {
            group.shared[slot] = CI::parse_color(group.colors[slot]);
        }
        if (available[slot] && !printing[slot]) {
            group.free_slots.push_back(slot);
        }
    }
    std::ranges::stable_partition(
        group.free_slots,
        [&group, is_empty](size_t slot) { return group.enabled[slot] == is_empty; }
    );
    return group;
}

/// A new printer group with the printer of @p group.
GroupColors new_group(const Preset::PresetInteractor& presets, const GroupColors& group)
{
    GroupColors result;
    result.colors           = group.colors;
    const size_t slot_count = group.colors.size();
    result.enabled          = std::vector<bool>(slot_count);
    result.shared           = std::vector<std::optional<CI::Rgba>>(slot_count);
    const std::vector<bool> available =
        combine_extruders(presets, {std::vector<bool>(slot_count, true)});
    for (size_t slot = 0; slot < slot_count; ++slot) {
        if (available[slot]) {
            result.free_slots.push_back(slot);
        }
    }
    return result;
}

CI::AddedColorsPlan
plan_colors(const GroupColors& group, const FileLoadingLogic::ImportedFileData& file)
{
    return CI::
        plan_added_colors(file.file_colors, used_colors(file), group.shared, group.free_slots);
}

/// @return True when some color got an extruder.
bool give_colors(
    GroupColors& group,
    FileLoadingLogic::ImportedFileData& file,
    const CI::AddedColorsPlan& plan
)
{
    FileLoadingLogic::remap_model_extruders(*file.model, plan.extruder_of_file_color);
    for (const auto& [slot, color] : plan.taken) {
        group.shared[slot]   = color;
        group.colors[slot]   = CI::to_hex(color);
        group.has_new_colors = true;
        SPDLOG_INFO(
            "{}: extruder {} gets the color {}",
            file.file_name,
            slot + 1,
            group.colors[slot]
        );
    }
    bool has_colors = false;
    for (const unsigned extruder : plan.extruder_of_file_color) {
        if (extruder > 0) {
            has_colors = true;
            std::erase(group.free_slots, static_cast<size_t>(extruder) - 1);
        }
    }
    return has_colors;
}

/// The selected printer group gets the colors and the extruders of @p group.
void apply_colors(ProjectInteractor& project_interactor, const GroupColors& group)
{
    enable_extruders(
        project_interactor,
        {group.enabled, to_flags(group.needed, project_interactor.selected_config_container())}
    );
    if (group.has_new_colors) {
        project_interactor.project_settings_interactor().set_colors_from_connect(
            project_interactor.selected_project_id(),
            project_interactor.selected_config_container_id(),
            group.colors
        );
    }
}

/// A file with more colors than the printer has extruders becomes a file per object: no bed prints all of
/// them, but every object may keep its own ones.
void split_files(std::vector<FileLoadingLogic::ImportedFileData>& files, size_t slot_count)
{
    std::vector<FileLoadingLogic::ImportedFileData> result;
    for (FileLoadingLogic::ImportedFileData& file : files) {
        const bool is_split = !file.file_colors.empty()
            && file.model.has_value()
            && file.model->objects.size() > 1
            && static_cast<size_t>(std::ranges::count(used_colors(file), true)) > slot_count;
        if (!is_split) {
            result.push_back(std::move(file));
            continue;
        }
        for (const ModelObject* object : file.model->objects) {
            FileLoadingLogic::ImportedFileData part;
            part.file_name         = object->name.empty() ? file.file_name : object->name;
            part.file_path         = file.file_path;
            part.geometry_only_3mf = file.geometry_only_3mf;
            part.file_colors       = file.file_colors;
            part.model.emplace();
            part.model->add_object(*object);
            result.push_back(std::move(part));
        }
    }
    files = std::move(result);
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

bool needs_extruder(const ModelObject& object)
{
    return prints_with_print_settings(object);
}

std::vector<bool> used_states(const std::vector<ModelObject*>& objects, size_t count)
{
    ExtruderIds ids;
    for (const ModelObject* object : objects) {
        add_extruders(*object, ids);
    }
    std::vector<bool> used(count);
    for (const unsigned int id : ids) {
        if (id <= count) {
            used[id - 1] = true;
        }
    }
    return used;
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

AddedFiles assign_extruders(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData>& files
)
{
    const Preset::PresetInteractor& presets = project_interactor.preset_interactor();
    Project& project                        = project_interactor.selected_project();
    const ConfigContainer& selected         = project_interactor.selected_config_container();
    const size_t slot_count                 = extruder_count(selected);
    AddedFiles result;
    if (slot_count == 0) {
        std::ranges::for_each(files, drop_colors);
        result.printer_groups.assign(files.size(), selected.id().id);
        return result;
    }
    if (slot_count > 1) {
        split_files(files, slot_count);
    }

    // The selected printer group, the other ones of the same printer and the ones to add.
    std::vector<GroupColors> groups{group_colors(presets, project, selected)};
    if (slot_count > 1) {
        for (const std::unique_ptr<ConfigContainer>& other : project.config_containers()) {
            if (other->id() != selected.id()
                && other->selected_preset().hw_config.id == selected.selected_preset().hw_config.id)
            {
                groups.push_back(group_colors(presets, project, *other));
            }
        }
    }

    std::vector<size_t> group_of_file;
    for (FileLoadingLogic::ImportedFileData& file : files) {
        size_t chosen = 0;
        if (file.model.has_value() && !file.file_colors.empty()) {
            CI::AddedColorsPlan plan = plan_colors(groups.front(), file);
            for (size_t g = 1; g < groups.size() && plan.merged > 0; ++g) {
                CI::AddedColorsPlan other = plan_colors(groups[g], file);
                if (other.merged == 0) {
                    plan   = std::move(other);
                    chosen = g;
                }
            }
            // On a printer with one extruder a group more would not help: it prints one color anyway.
            if (plan.merged > 0 && slot_count > 1) {
                GroupColors added         = new_group(presets, groups.front());
                CI::AddedColorsPlan other = plan_colors(added, file);
                if (other.merged < plan.merged) {
                    plan   = std::move(other);
                    chosen = groups.size();
                    groups.push_back(std::move(added));
                }
            }
            result.has_colors = give_colors(groups[chosen], file, plan) || result.has_colors;
            if (chosen > 0) {
                result.moved_files.push_back(file.file_name);
            }
        }
        if (file.model.has_value()) {
            for (const ModelObject* object : file.model->objects) {
                add_extruders(*object, groups[chosen].needed);
            }
        }
        group_of_file.push_back(chosen);
    }

    const bool is_changed = std::ranges::any_of(groups, &GroupColors::has_new_colors)
        || std::ranges::any_of(group_of_file, [](size_t g) { return g > 0; });
    if (is_changed) {
        project_interactor.undo_provider().before_colors_change();
    }
    // The selected one goes last, unless all the files are elsewhere: then theirs stays selected.
    const SelectionId selected_id = selected.id().id;
    for (size_t g = groups.size(); g-- > 0;) {
        if (std::ranges::find(group_of_file, g) == group_of_file.end()) {
            continue;
        }
        if (groups[g].id == Domain::INVALID_ID) {
            project_interactor.select_config_container(selected_id);
            groups[g].id = project_interactor.add_config_container();
        } else {
            project_interactor.select_config_container(groups[g].id);
        }
        apply_colors(project_interactor, groups[g]);
    }
    for (const size_t g : group_of_file) {
        result.printer_groups.push_back(groups[g].id);
    }
    return result;
}

AddedModels add_files(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData> files,
    const Domain::BedRef& bed,
    const FileLoadingLogic::ImportOptions& options,
    IMessageDialogProvider* dialog_provider,
    UndoSnapshotType snapshot_type
)
{
    AddedFiles assigned = assign_extruders(project_interactor, files);
    AddedModels result;
    result.has_colors  = assigned.has_colors;
    result.moved_files = std::move(assigned.moved_files);

    std::map<SelectionId, std::vector<FileLoadingLogic::ImportedFileData>> files_of_group;
    for (size_t i = 0; i < files.size(); ++i) {
        files_of_group[assigned.printer_groups.at(i)].push_back(std::move(files[i]));
    }
    std::vector<std::pair<Domain::ElementRefs, Domain::BedRef>> bed_of_instances;
    for (auto& [group_id, group_files] : files_of_group) {
        const ConfigContainer& group =
            *project_interactor.selected_project().find_config_container(group_id);
        const Domain::BedRef group_bed          = group_id == bed.config_container_id ?
                     bed :
                     Domain::BedRef{group_id, group.bed_instances().front()->id().id};
        const Domain::BedInstance& bed_instance = group.find_bed_instance(group_bed.instance_id);
        FileLoadingLogic::ImportToSceneResult added = FileLoadingLogic::add_imported_files_to_scene(
            std::move(group_files),
            project_interactor.scene_interactor(),
            group.bed().center()
                + Algorithms::Point::to_2d(bed_instance.transformation.get_offset()),
            options
        );
        result.geometry_only_3mf = result.geometry_only_3mf || added.geometry_only_3mf;
        result.instances
            .insert(result.instances.end(), added.instances.begin(), added.instances.end());
        bed_of_instances.emplace_back(std::move(added.instances), group_bed);
    }
    // Queued, so the undo step is taken once, when all of them are arranged.
    for (const auto& [instances, group_bed] : bed_of_instances) {
        FitToBed::move_instances_to_bed(
            project_interactor,
            instances,
            group_bed,
            dialog_provider,
            snapshot_type
        );
    }
    return result;
}

std::optional<AddedModels> paste_objects(
    ProjectInteractor& project_interactor,
    SelectionId source_project_id,
    const Domain::ElementRefs& instances
)
{
    const Domain::BedRef bed =
        project_interactor.scene_interactor().bed_selection().last_selected_bed();
    const ConfigContainer* target =
        project_interactor.selected_project().find_config_container(bed.config_container_id);
    if (target == nullptr || extruder_count(*target) == 0) {
        return std::nullopt;
    }

    Project& source = project_interactor.project(source_project_id);
    std::map<size_t, std::vector<size_t>> instances_of_object;
    for (const Domain::ElementRef& ref : instances) {
        instances_of_object[ref.object_id].push_back(ref.instance_id);
    }
    // A file per printer group, as if they were read from the project.
    std::map<const ConfigContainer*, FileLoadingLogic::ImportedFileData> files_of_group;
    for (const auto& [object_id, instance_ids] : instances_of_object) {
        const ModelObject* object = source.find_object_by_id(object_id);
        if (object == nullptr || object->instances.empty()) {
            continue;
        }
        const ConfigContainer* group = source.find_config_container(
            object->instances.front()->get_last_bed().config_container_id
        );
        if (group == nullptr || extruder_count(*group) == 0) {
            return std::nullopt;
        }
        FileLoadingLogic::ImportedFileData& file = files_of_group[group];
        if (!file.model.has_value()) {
            file.file_name   = object->name;
            file.file_colors = ProjectFileColors::state_colors(*group);
            file.model.emplace();
        }
        ModelObject* copy = file.model->add_object(ModelObject::new_clone(*object, instance_ids));
        Algorithms::ModelObject::sort_volumes(copy);
        if (needs_extruder(*copy)) {
            const int extruder =
                group->selected_preset()
                    .print.config_box()
                    .items.opt(DEFAULT_FEATURES.front())
                    .get<int>();
            copy->object_settings.items.opt("extruder").set(std::max(extruder, 1));
        }
    }
    const bool is_same_group =
        files_of_group.size() == 1 && files_of_group.begin()->first == target;
    if (files_of_group.empty() || is_same_group) {
        return std::nullopt;
    }

    std::vector<FileLoadingLogic::ImportedFileData> files;
    for (auto& [group, file] : files_of_group) {
        files.push_back(std::move(file));
    }
    return add_files(
        project_interactor,
        std::move(files),
        bed,
        {},
        nullptr,
        UndoSnapshotType::PasteObjects
    );
}

void fit_to_extruders(ProjectInteractor& project_interactor)
{
    const ConfigContainer& config_container = project_interactor.selected_config_container();
    const size_t slot_count                 = extruder_count(config_container);
    Domain::Model& model                    = project_interactor.selected_project().model();
    constexpr size_t STATE_COUNT = Domain::TriangleSelector::TRIANGLE_STATE_TYPE_COUNT - 1;
    const std::vector<bool> used = used_states(model.objects, STATE_COUNT);

    bool is_missing = false;
    for (size_t i = slot_count; i < used.size(); ++i) {
        is_missing = is_missing
            || (used[i]
                && std::ranges::none_of(
                    config_container.virtual_extruders(),
                    [i](const Domain::VirtualExtruder& mix) { return mix.id == i + 1; }
                ));
    }
    if (slot_count == 0 || !is_missing) {
        return;
    }
    std::vector<unsigned> extruder_of_state(used.size(), 0);
    unsigned next = 0;
    for (size_t i = 0; i < used.size() && slot_count > 1; ++i) {
        if (used[i] && next < slot_count) {
            extruder_of_state[i] = ++next;
        }
    }
    FileLoadingLogic::remap_model_extruders(model, extruder_of_state);
}

void assign_part_extruders(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData>& files,
    Domain::ModelVolumeType type
)
{
    const Preset::PresetInteractor& presets = project_interactor.preset_interactor();
    Project& project                        = project_interactor.selected_project();
    const ConfigContainer& config_container = project_interactor.selected_config_container();
    const bool has_extruders                = extruder_count(config_container) > 0;
    GroupColors group;
    if (has_extruders) {
        group = group_colors(presets, project, config_container);
    }
    for (FileLoadingLogic::ImportedFileData& file : files) {
        const bool has_one_volume = file.model.has_value()
            && file.model->objects.size() == 1
            && file.model->objects.front()->volumes.size() == 1;
        if (!has_one_volume) {
            continue;
        }
        if (type != Domain::ModelVolumeType::MODEL_PART || !has_extruders) {
            drop_colors(file);
            continue;
        }
        if (!file.file_colors.empty()) {
            // Only the volume is added, without the settings of its object.
            ModelObject& object = *file.model->objects.front();
            ModelVolume& volume = *object.volumes.front();
            if (needs_own_extruder(volume) && own_extruder(object) > 0) {
                volume.volume_settings.overrides.set("extruder", own_extruder(object));
            }
            give_colors(group, file, plan_colors(group, file));
        }
        add_extruders(*file.model->objects.front(), group.needed);
    }
    if (!has_extruders) {
        return;
    }
    if (group.has_new_colors) {
        project_interactor.undo_provider().before_colors_change();
    }
    apply_colors(project_interactor, group);
}

} // namespace Slic3r::Biz::ModelColors
