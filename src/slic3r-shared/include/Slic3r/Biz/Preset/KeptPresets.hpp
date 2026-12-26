#pragma once

#include <string>
#include <vector>

#include "Slic3r/Biz/Preset/PresetInteractorProjectContext.hpp"

/**
 * @brief The presets a project keeps on its own (PresetOrigin::Runtime): the ones loaded from a 3mf
 * which differ from the installed presets, and the ones detached from a removed user preset.
 *
 * Only the evaluated presets know which presets belong below them. Without the functions here a kept
 * print preset would offer nothing but the tool print and the material presets of its own file.
 */
namespace Slic3r::Biz::Preset::KeptPresets {

/**
 * @brief Lists the evaluated presets below the kept ones, and the kept materials below every print.
 *
 * - A kept printer (print) preset offers the presets below the evaluated printer (print) preset
 *   closest to it, next to its own ones.
 * - A kept print preset is offered with every printer preset of the hw config.
 * - A kept material preset is offered with every print preset of the hw config and in every slot
 *   whose tool is the same.
 *
 * So they can be selected again after another printer, print or material preset was selected.
 *
 * Nothing which is already in @p runtime is replaced. The added evaluated presets hold their
 * original origin, so they are re-created together with the evaluated presets of the bundle.
 * @param evaluated The evaluated presets of @p hw_config, from the bundle or from the project.
 */
void complete(
    RuntimePresets& runtime,
    const Domain::Preset::HwPrinterConfig& hw_config,
    const std::vector<Domain::Preset::EvaluatedPrinterPreset>& evaluated
);

/**
 * @brief Lists the evaluated presets again after the ones of @p hw_config changed, e.g. with another
 * nozzle: the ones added by complete() are replaced, the kept ones stay.
 */
void refresh(
    RuntimePresets& runtime,
    const Domain::Preset::HwPrinterConfig& hw_config,
    const std::vector<Domain::Preset::EvaluatedPrinterPreset>& evaluated
);

/**
 * @brief Keeps the presets of @p from below @p to as well, if both are the same printer with the same
 * tools. Selecting a printer may give the project a copy of its hw config with another id.
 * @param evaluated The evaluated presets of @p to.
 */
void carry_over(
    RuntimePresets& runtime,
    const Domain::Preset::HwPrinterConfig& from,
    const Domain::Preset::HwPrinterConfig& to,
    const std::vector<Domain::Preset::EvaluatedPrinterPreset>& evaluated
);

/**
 * @brief Finds a preset which the project already keeps with the settings of @p preset, whatever
 * its id is: a preset of a file gets another id when its own one is taken by an evaluated preset.
 * @param items Items of a preset project view.
 */
template <typename Preset>
[[nodiscard]] const Preset* find_twin(const auto& items, const Preset& preset)
{
    Preset twin = preset;
    for (const auto& [item, is_runtime] : items) {
        twin.id = item.get().id;
        if (item.get().origin == Domain::Preset::PresetOrigin::Runtime
            && item.get().has_same_values(twin))
        {
            return &item.get();
        }
    }
    return nullptr;
}

/**
 * @brief Id for a material preset of a file which is about to be kept.
 *
 * The same settings in two slots get the same id, different settings never share it.
 * @param key      The print preset the material is kept below.
 * @param id_taken Tells whether the id of @p material belongs to other settings already.
 */
[[nodiscard]] std::string material_id(
    const RuntimePresets& runtime,
    const RuntimePresets::HwConfingPrinterPrintKey& key,
    const RuntimePresets::MaterialPreset& material,
    bool id_taken
);

} // namespace Slic3r::Biz::Preset::KeptPresets
