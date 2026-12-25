#include "Slic3r/App/Undo/PrinterGroupHistory.hpp"

#include <algorithm>

namespace Slic3r::App::Undo {

namespace {

ExtruderColors merge(ExtruderColors colors, const ExtruderColors& previous_colors)
{
    if (colors.size() < previous_colors.size()) {
        colors.insert(
            colors.end(),
            previous_colors.begin() + static_cast<std::ptrdiff_t>(colors.size()),
            previous_colors.end()
        );
    }
    return colors;
}

LayerCodes merge(LayerCodes codes, const LayerCodes& previous_codes)
{
    codes.insert(previous_codes.begin(), previous_codes.end());
    return codes;
}

} // namespace

template <typename Value>
void PrinterGroupHistory<Value>::remember(const Values& values)
{
    for (const auto& [printer_group_id, value] : values) {
        PrinterGroup& printer_group = m_printer_groups[printer_group_id];
        if (printer_group.periods.empty()) {
            printer_group.periods.emplace_back();
        }
        Value& remembered = printer_group.periods[printer_group.current].value;
        remembered        = merge(value, remembered);
    }
}

template <typename Value>
void PrinterGroupHistory<Value>::before_change(const Values& values)
{
    remember(values);
    m_is_changing = true;
}

template <typename Value>
void PrinterGroupHistory<Value>::on_step_added(size_t snapshot_id, const Values& values)
{
    for (auto& [_, printer_group] : m_printer_groups) {
        if (!printer_group.periods.empty()) {
            printer_group.periods.resize(printer_group.current + 1);
        }
    }
    if (m_is_changing) {
        for (const auto& [printer_group_id, value] : values) {
            PrinterGroup& printer_group = m_printer_groups[printer_group_id];
            if (printer_group.periods.empty()) {
                continue;
            }
            const Value& previous_value = printer_group.periods.back().value;
            Value new_value             = merge(value, previous_value);
            if (new_value != previous_value) {
                printer_group.periods.push_back({snapshot_id, std::move(new_value)});
                ++printer_group.current;
            }
        }
        m_is_changing = false;
    }
    remember(values);
}

template <typename Value>
typename PrinterGroupHistory<Value>::Values
PrinterGroupHistory<Value>::on_step_selected(size_t snapshot_id, const Values& values)
{
    if (!m_is_changing) {
        remember(values);
    }
    m_is_changing = false;

    Values result;
    for (auto& [printer_group_id, printer_group] : m_printer_groups) {
        const auto next = std::ranges::
            upper_bound(printer_group.periods, snapshot_id, {}, &Period::first_snapshot_id);
        printer_group.current =
            static_cast<size_t>(std::distance(printer_group.periods.begin(), next)) - 1;
        result.emplace(printer_group_id, printer_group.periods[printer_group.current].value);
    }
    return result;
}

template class PrinterGroupHistory<ExtruderColors>;
template class PrinterGroupHistory<LayerCodes>;

} // namespace Slic3r::App::Undo
