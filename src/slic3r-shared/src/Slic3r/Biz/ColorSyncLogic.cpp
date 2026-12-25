#include "Slic3r/Biz/ColorSyncLogic.hpp"

#include "Slic3r/Biz/Algorithms/Color.hpp"
#include "Slic3r/Biz/Algorithms/ColorMatching.hpp"
#include "Slic3r/Biz/ExtruderInteractor.hpp"
#include "Slic3r/Biz/I18N.hpp"
#include "Slic3r/Biz/IUndoProvider.hpp"
#include "Slic3r/Biz/PhysicalPrinter/PhysicalPrinterInteractor.hpp"
#include "Slic3r/Biz/Preset/PresetInteractor.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Biz/ProjectSettingsInteractor.hpp"
#include "Slic3r/Domain/ConfigContainer.hpp"

#include <algorithm>

namespace Slic3r::Biz::ColorSyncLogic {

using Domain::ColorRGB;
using PhysicalPrinter::LoadedMaterial;
using PhysicalPrinter::PhysicalPrinterInteractor;

namespace {

/// CIEDE2000, shades of one color are below it, neighbouring colors as red and orange above it.
constexpr double SIMILAR_COLOR_DIFFERENCE = 15.;

LoadedMaterial loaded_material(const PhysicalPrinterInteractor& printers, size_t slot)
{
    return PhysicalPrinter::loaded_material(printers.selected_physical_printer_data(), slot);
}

bool has_material_types(
    const PhysicalPrinterInteractor& printers,
    const Domain::Preset::SelectedPreset& preset
)
{
    for (size_t slot = 0; slot < preset.materials.size(); ++slot) {
        const std::string loaded = loaded_material(printers, slot).type;
        const auto selected      = preset.materials[slot].config_box().find("filament_type");
        if (!loaded.empty() && selected.item && selected.item->get<std::string>() != loaded) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> encode(const std::vector<ColorRGB>& colors)
{
    std::vector<std::string> result;
    for (const ColorRGB& color : colors) {
        result.push_back(Algorithms::Color::encode_color(color));
    }
    return result;
}

} // namespace

tl::expected<ColorSync, std::string> prepare(ProjectInteractor& project_interactor)
{
    PhysicalPrinterInteractor& printers     = project_interactor.physical_printer_interactor();
    ProjectSettingsInteractor& settings     = project_interactor.project_settings_interactor();
    const Preset::PresetInteractor& presets = project_interactor.preset_interactor();
    const Domain::SelectionId project_id    = project_interactor.selected_project_id();
    const Domain::SelectionId printer_group = project_interactor.selected_config_container_id();

    if (!printers.is_connect_printer_selected()) {
        return tl::make_unexpected(
            // TRN Shown when the colors are synced without a printer they can be read from.
            _u8L("Select a printer from Prusa Connect to sync the colors of its filaments.")
        );
    }

    ColorSync sync;
    sync.project_colors = settings.get_colors(project_id, printer_group);

    std::vector<unsigned int> loaded_extruders;
    std::vector<ColorRGB> loaded_colors;
    for (size_t slot = 0; slot < sync.project_colors.size(); ++slot) {
        ColorRGB color;
        if (Algorithms::Color::decode_color(loaded_material(printers, slot).color, color)) {
            sync.loaded_colors.emplace_back(color);
            loaded_extruders.push_back(static_cast<unsigned int>(slot + 1));
            loaded_colors.push_back(color);
        } else {
            sync.loaded_colors.emplace_back(std::nullopt);
        }
    }
    if (loaded_colors.empty()) {
        return tl::make_unexpected(
            // TRN Shown when the colors are synced with a printer which does not know them.
            _u8L("The printer does not report the color of any loaded filament.")
        );
    }

    if (!has_material_types(printers, presets.selected_printer_preset())) {
        // Picking the printer again selects the types of the filaments loaded since then.
        if (!printers.select_uuid(printers.selected_uuid())) {
            return tl::make_unexpected(std::string{});
        }
        settings.set_colors_from_connect(project_id, printer_group, encode(sync.project_colors));
    }

    const std::vector<bool> none(sync.project_colors.size());
    sync.usages =
        project_interactor.extruder_interactor().find_usages(project_id, printer_group, none);

    std::vector<ColorRGB> used_colors;
    for (const ExtruderUsage& usage : sync.usages) {
        used_colors.push_back(sync.project_colors[usage.extruder_id - 1]);
    }
    const std::vector<size_t> matches =
        Algorithms::ColorMatching::match_colors(used_colors, loaded_colors);
    for (size_t i = 0; i < sync.usages.size(); ++i) {
        sync.targets[sync.usages[i].extruder_id] = loaded_extruders[matches[i]];
    }
    return sync;
}

ColorRGB
synced_color(const ColorSync& sync, const ExtruderTargets& targets, unsigned int extruder_id)
{
    if (const std::optional<ColorRGB>& loaded = sync.loaded_colors.at(extruder_id - 1)) {
        return *loaded;
    }
    const auto source =
        std::ranges::find(targets, extruder_id, &ExtruderTargets::value_type::second);
    return sync.project_colors.at((source != targets.end() ? source->first : extruder_id) - 1);
}

bool is_similar(const ColorSync& sync, unsigned int extruder_id, unsigned int target_id)
{
    const std::optional<ColorRGB>& loaded = sync.loaded_colors.at(target_id - 1);
    return loaded.has_value()
        && Algorithms::ColorMatching::
               color_difference(sync.project_colors.at(extruder_id - 1), *loaded)
        <= SIMILAR_COLOR_DIFFERENCE;
}

void
apply(ProjectInteractor& project_interactor, const ColorSync& sync, const ExtruderTargets& targets)
{
    ExtruderInteractor& extruders           = project_interactor.extruder_interactor();
    const Domain::SelectionId project_id    = project_interactor.selected_project_id();
    const Domain::SelectionId printer_group = project_interactor.selected_config_container_id();

    extruders.remap_extruders(project_id, printer_group, targets);

    std::vector<bool> enabled = extruders.used_extruders(project_id, printer_group);
    std::vector<bool> loaded  = enabled;
    std::vector<ColorRGB> colors;
    for (size_t slot = 0; slot < sync.loaded_colors.size(); ++slot) {
        colors.push_back(synced_color(sync, targets, static_cast<unsigned int>(slot + 1)));
        loaded[slot] = loaded[slot] || sync.loaded_colors[slot].has_value();
    }
    // Loaded nozzles which share no print preset with the used ones stay disabled.
    if (project_interactor.preset_interactor().has_common_print_preset(loaded)) {
        enabled = loaded;
    }
    extruders.merge_extruders(project_id, printer_group, {}, enabled);

    project_interactor.project_settings_interactor()
        .set_colors_from_connect(project_id, printer_group, encode(colors));
    project_interactor.undo_provider().take_snapshot(UndoSnapshotType::EditExtruders);
}

} // namespace Slic3r::Biz::ColorSyncLogic
