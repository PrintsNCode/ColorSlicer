#include "Slic3r/Biz/Preset/KeptPresets.hpp"

#include <algorithm>
#include <optional>
#include <ranges>
#include <set>
#include <tuple>

#include "Slic3r/Biz/Preset/IO/PresetSaver.hpp"
#include "Slic3r/Uuid.hpp"

namespace Slic3r::Biz::Preset::KeptPresets {

using Domain::Preset::EvaluatedPrinterPreset;
using Domain::Preset::EvaluatedPrintPreset;
using Domain::Preset::HwPrinterConfig;
using Domain::Preset::PresetOrigin;

namespace {

bool is_kept(const auto& preset)
{
    return preset.origin == PresetOrigin::Runtime;
}

std::string string_value(const auto& preset, const std::string& key)
{
    const auto* item = preset.config_box().items.find(key);
    return item != nullptr ? item->template get<std::string>() : std::string{};
}

bool same_layer_height(const auto& a, const auto& b)
{
    const auto* height_a = a.config_box().items.find("layer_height");
    const auto* height_b = b.config_box().items.find("layer_height");
    return height_a != nullptr && height_b != nullptr
        && height_a->template get<double>() == height_b->template get<double>();
}

bool contains_id(const auto& presets, const std::string& id)
{
    return std::ranges::any_of(presets, [&id](const auto& preset) { return preset.id == id; });
}

/**
 * @brief The evaluated preset closest to @p kept: the one it is or was made from, otherwise the one
 * with the most in common with it. The first one if there is nothing in common.
 */
template <typename Evaluated>
const Evaluated* closest(
    const std::vector<Evaluated>& candidates,
    const typename Evaluated::Preset& kept,
    const std::string& default_preset
)
{
    const auto based_on = [&kept](const char* feature)
    { return Domain::Preset::get_feature<std::string>(kept.features, feature); };
    const std::optional<std::string> origin_id      = based_on(IO::FEATURE_BASED_ID);
    const std::optional<std::string> origin_root_id = based_on(IO::FEATURE_BASED_ROOT_ID);

    // From the most to the least important. Presets of all the layer heights may have the same root.
    const auto rank = [&](const Evaluated& candidate)
    {
        const auto& preset = candidate.preset;
        return std::tuple{
            preset.id == kept.id || preset.id == origin_id,
            preset.short_name() == kept.short_name(),
            same_layer_height(preset, kept),
            preset.root_id == kept.root_id || preset.root_id == origin_root_id,
            preset.id == default_preset || preset.short_name() == default_preset
        };
    };
    const auto it = std::ranges::max_element(candidates, {}, rank);
    return it == candidates.end() ? nullptr : &*it;
}

/** @brief Adds the tool print and material presets below @p print, if they aren't there. */
void add_presets_below_print(
    RuntimePresets& runtime,
    const HwPrinterConfig& hw_config,
    const RuntimePresets::HwConfingPrinterPrintKey& key,
    const EvaluatedPrintPreset& print
)
{
    for (size_t tool = 0; tool < print.tools.size() && tool < hw_config.tool_count; ++tool) {
        for (const auto& tool_print : print.tools[tool]) {
            if (runtime.find_tool_print_preset_by_id(key, tool, tool_print.preset.id) == nullptr) {
                runtime.add_tool_print(key, hw_config, tool, tool_print.preset);
            }
        }
    }
    const size_t slot_count = hw_config.material_slot_count();
    for (size_t slot = 0; slot < print.materials.size() && slot < slot_count; ++slot) {
        for (const auto& material : print.materials[slot]) {
            if (runtime.find_material_preset_by_id(key, slot, material.preset.id) == nullptr) {
                runtime.add_material(key, hw_config, slot, material.preset);
            }
        }
    }
}

struct KeptPrint
{
    RuntimePresets::PrintPreset print;
    RuntimePresets::AllToolPrints tools; ///< The kept ones below it.
};

/** @brief The print presets the project keeps for the printer, without repeating. */
std::vector<KeptPrint> kept_prints(const RuntimePresets& runtime, const HwPrinterConfig& hw_config)
{
    std::vector<KeptPrint> kept;
    for (const auto& [key, prints] : runtime.print) {
        if (std::get<0>(key) != hw_config.id) {
            continue;
        }
        for (const auto& print : prints) {
            if (!is_kept(print)) {
                continue;
            }
            auto known = std::ranges::
                find_if(kept, [&print](const KeptPrint& k) { return k.print.id == print.id; });
            if (known == kept.end()) {
                known = kept.insert(kept.end(), {print, {}});
            }
            const auto tools =
                runtime.tool_print.find({hw_config.id, std::get<1>(key), print.id});
            if (tools == runtime.tool_print.end()) {
                continue;
            }
            known->tools.resize(std::max(known->tools.size(), tools->second.size()));
            for (size_t tool = 0; tool < tools->second.size(); ++tool) {
                for (const auto& tool_print : tools->second[tool]) {
                    if (is_kept(tool_print) && !contains_id(known->tools[tool], tool_print.id)) {
                        known->tools[tool].push_back(tool_print);
                    }
                }
            }
        }
    }
    return kept;
}

/** @brief The materials the project keeps for the printer, by slot and without repeating. */
RuntimePresets::AllSlotMaterials
kept_materials(const RuntimePresets& runtime, const HwPrinterConfig& hw_config)
{
    using Domain::Preset::MaterialIterator;

    const size_t slot_count = hw_config.material_slot_count();
    RuntimePresets::AllSlotMaterials kept(slot_count);
    const auto add = [&kept](size_t slot, const RuntimePresets::MaterialPreset& material)
    {
        if (!contains_id(kept[slot], material.id)) {
            kept[slot].push_back(material);
        }
    };

    for (const auto& [key, slots] : runtime.material) {
        if (std::get<0>(key) != hw_config.id) {
            continue;
        }
        for (size_t slot = 0; slot < slots.size() && slot < slot_count; ++slot) {
            for (const auto& material : slots[slot]) {
                if (is_kept(material)) {
                    add(slot, material);
                }
            }
        }
    }

    // The own materials of a slot go first, then the ones of the slots with the same tool.
    const RuntimePresets::AllSlotMaterials own = kept;
    const auto tool_of = [&hw_config](size_t slot) -> const Domain::Preset::HwToolConfig&
    { return MaterialIterator::from_slot_index(hw_config, slot).tool_config(); };
    for (size_t slot = 0; slot < slot_count; ++slot) {
        for (size_t other = 0; other < slot_count; ++other) {
            if (other == slot || own[other].empty() || tool_of(slot) != tool_of(other)) {
                continue;
            }
            for (const auto& material : own[other]) {
                add(slot, material);
            }
        }
    }
    return kept;
}

bool is_same_printer(const HwPrinterConfig& a, const HwPrinterConfig& b)
{
    return a.technology == b.technology && a.model == b.model && a.tool_count == b.tool_count
        && a.material_slot_count() == b.material_slot_count()
        && std::ranges::equal(
            a.tools,
            b.tools,
            {},
            &Domain::Preset::HwToolConfig::id,
            &Domain::Preset::HwToolConfig::id
        );
}

} // namespace

void complete(
    RuntimePresets& runtime,
    const HwPrinterConfig& hw_config,
    const std::vector<EvaluatedPrinterPreset>& evaluated
)
{
    if (runtime.printer.empty() && runtime.print.empty() && runtime.material.empty()) {
        return;
    }
    // The printer presets with the evaluated one which knows the presets below them.
    std::vector<std::pair<std::string, const EvaluatedPrinterPreset*>> printers;
    for (const EvaluatedPrinterPreset& printer : evaluated) {
        printers.emplace_back(printer.preset.id, &printer);
    }
    if (const auto it = runtime.printer.find(hw_config.id); it != runtime.printer.end()) {
        for (const auto& printer : it->second) {
            const bool is_evaluated = std::ranges::
                any_of(evaluated, [&printer](const auto& e) { return e.preset.id == printer.id; });
            if (!is_evaluated) {
                printers.emplace_back(printer.id, closest(evaluated, printer, {}));
            }
        }
    }

    const std::vector<KeptPrint> prints              = kept_prints(runtime, hw_config);
    const RuntimePresets::AllSlotMaterials materials = kept_materials(runtime, hw_config);

    for (const auto& [printer_id, evaluated_printer] : printers) {
        const RuntimePresets::HwConfigPrinterKey printer_key{hw_config.id, printer_id};
        const auto print_key = [&](const std::string& print_id)
        { return RuntimePresets::HwConfingPrinterPrintKey{hw_config.id, printer_id, print_id}; };

        std::set<std::string> print_ids;
        if (evaluated_printer != nullptr) {
            // 1. A kept printer preset offers the prints of the closest evaluated one.
            const bool printer_is_kept = evaluated_printer->preset.id != printer_id;
            for (const EvaluatedPrintPreset& print : evaluated_printer->prints) {
                print_ids.insert(print.preset.id);
                if (!printer_is_kept) {
                    continue;
                }
                if (runtime.find_print_preset_by_id(printer_key, print.preset.id) == nullptr) {
                    runtime.print[printer_key].push_back(print.preset);
                }
                add_presets_below_print(runtime, hw_config, print_key(print.preset.id), print);
                runtime.closest_print[print_key(print.preset.id)] = {
                    evaluated_printer->preset.id,
                    print.preset.id
                };
            }
        }

        // 2. The kept print presets are offered with every printer preset.
        for (const KeptPrint& kept : prints) {
            if (print_ids.contains(kept.print.id)) {
                continue;
            }
            if (runtime.find_print_preset_by_id(printer_key, kept.print.id) == nullptr) {
                runtime.print[printer_key].push_back(kept.print);
            }
            const auto key = print_key(kept.print.id);
            for (size_t tool = 0; tool < kept.tools.size(); ++tool) {
                for (const auto& tool_print : kept.tools[tool]) {
                    if (runtime.find_tool_print_preset_by_id(key, tool, tool_print.id) == nullptr) {
                        runtime.add_tool_print(key, hw_config, tool, tool_print);
                    }
                }
            }
        }

        // 3. A kept print preset offers the presets below the closest evaluated one.
        if (const auto it = runtime.print.find(printer_key); it != runtime.print.end()) {
            for (const auto& print : it->second) {
                if (!print_ids.insert(print.id).second || evaluated_printer == nullptr) {
                    continue;
                }
                const EvaluatedPrintPreset* evaluated_print = closest(
                    evaluated_printer->prints,
                    print,
                    string_value(evaluated_printer->preset, "default_print")
                );
                if (evaluated_print == nullptr) {
                    continue;
                }
                add_presets_below_print(runtime, hw_config, print_key(print.id), *evaluated_print);
                // The own ones go first: they are selected together with the print preset.
                for (auto& tool_prints : runtime.tool_print[print_key(print.id)]) {
                    std::ranges::stable_partition(
                        tool_prints,
                        &is_kept<RuntimePresets::ToolPrintPreset>
                    );
                }
                runtime.closest_print[print_key(print.id)] = {
                    evaluated_printer->preset.id,
                    evaluated_print->preset.id
                };
            }
        }

        // 4. The kept materials are offered with every print preset.
        for (const std::string& print_id : print_ids) {
            const EvaluatedPrintPreset* evaluated_print = evaluated_printer == nullptr ?
                nullptr :
                evaluated_printer->find_print_preset_by_id(print_id);
            for (size_t slot = 0; slot < materials.size(); ++slot) {
                for (const auto& material : materials[slot]) {
                    // An evaluated one with the same id is listed instead.
                    const bool is_listed = (evaluated_print != nullptr
                                            && evaluated_print
                                                    ->find_material_preset_by_id(slot, material.id)
                                                != nullptr)
                        || runtime.find_material_preset_by_id(print_key(print_id), slot, material.id)
                            != nullptr;
                    if (!is_listed) {
                        runtime.add_material(print_key(print_id), hw_config, slot, material);
                    }
                }
            }
        }
    }
}

void refresh(
    RuntimePresets& runtime,
    const HwPrinterConfig& hw_config,
    const std::vector<EvaluatedPrinterPreset>& evaluated
)
{
    const auto erase_evaluated = [](auto& presets)
    { std::erase_if(presets, [](const auto& preset) { return !is_kept(preset); }); };
    const auto is_below = [&hw_config](const auto& key) { return std::get<0>(key) == hw_config.id; };

    if (const auto it = runtime.printer.find(hw_config.id); it != runtime.printer.end()) {
        erase_evaluated(it->second);
    }
    for (auto& [key, prints] : runtime.print) {
        if (is_below(key)) {
            erase_evaluated(prints);
        }
    }
    for (auto& [key, tools] : runtime.tool_print) {
        if (is_below(key)) {
            std::ranges::for_each(tools, erase_evaluated);
        }
    }
    for (auto& [key, slots] : runtime.material) {
        if (is_below(key)) {
            std::ranges::for_each(slots, erase_evaluated);
        }
    }
    std::erase_if(runtime.closest_print, [&](const auto& item) { return is_below(item.first); });
    complete(runtime, hw_config, evaluated);
}

void carry_over(
    RuntimePresets& runtime,
    const HwPrinterConfig& from,
    const HwPrinterConfig& to,
    const std::vector<EvaluatedPrinterPreset>& evaluated
)
{
    if (from.id == to.id || !is_same_printer(from, to)) {
        return;
    }
    // The presets below @p to are added to the maps while iterating them, which is fine for a map.
    const auto add = [](auto& presets, const auto& preset)
    {
        if (is_kept(preset) && !contains_id(presets, preset.id)) {
            presets.push_back(preset);
        }
    };

    if (const auto it = runtime.printer.find(from.id); it != runtime.printer.end()) {
        for (const auto& printer : it->second) {
            add(runtime.printer[to.id], printer);
        }
    }
    for (const auto& [key, prints] : runtime.print) {
        if (std::get<0>(key) == from.id) {
            for (const auto& print : prints) {
                add(runtime.print[{to.id, std::get<1>(key)}], print);
            }
        }
    }
    for (const auto& [key, tools] : runtime.tool_print) {
        if (std::get<0>(key) != from.id) {
            continue;
        }
        auto& target = runtime.tool_print[{to.id, std::get<1>(key), std::get<2>(key)}];
        target.resize(std::max(target.size(), tools.size()));
        for (size_t tool = 0; tool < tools.size(); ++tool) {
            for (const auto& tool_print : tools[tool]) {
                add(target[tool], tool_print);
            }
        }
    }
    for (const auto& [key, slots] : runtime.material) {
        if (std::get<0>(key) != from.id) {
            continue;
        }
        auto& target = runtime.material[{to.id, std::get<1>(key), std::get<2>(key)}];
        target.resize(std::max(target.size(), slots.size()));
        for (size_t slot = 0; slot < slots.size(); ++slot) {
            for (const auto& material : slots[slot]) {
                add(target[slot], material);
            }
        }
    }
    complete(runtime, to, evaluated);
}

std::string material_id(
    const RuntimePresets& runtime,
    const RuntimePresets::HwConfingPrinterPrintKey& key,
    const RuntimePresets::MaterialPreset& material,
    bool id_taken
)
{
    if (const auto slots = runtime.material.find(key); slots != runtime.material.end()) {
        RuntimePresets::MaterialPreset twin = material;
        for (const auto& kept : slots->second | std::views::join) {
            if (!is_kept(kept)) {
                continue;
            }
            twin.id = kept.id;
            if (kept.has_same_values(twin)) {
                return kept.id;
            }
            id_taken = id_taken || kept.id == material.id;
        }
    }
    return id_taken ? generate_uuid() : material.id;
}

} // namespace Slic3r::Biz::Preset::KeptPresets
