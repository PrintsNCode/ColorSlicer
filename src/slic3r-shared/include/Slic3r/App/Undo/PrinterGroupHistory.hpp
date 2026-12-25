#pragma once

#include "Slic3r/Domain/CustomGCode.hpp"
#include "Slic3r/Domain/SelectionId.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::App::Undo {

/**
 * @brief ColorSlicer: a value of every printer group that undo and redo bring back.
 *
 * The undo stack does not know the value. Most of its changes make no step (a color picked by hand, a
 * pause in the layer slider), so undoing another action must not touch them, as it does not touch the
 * presets. Only a step that changes the value itself ("Sync colors from printer", a file added with its
 * colors) is undone with it.
 *
 * So the steps form periods, a step that changes the value starts a new one. A period remembers the last
 * value it had, going to a step of another period brings it back.
 */
template <typename Value>
class PrinterGroupHistory
{
public:
    using Values = std::map<Domain::SelectionId, Value>;

    /**
     * @brief The next step changes the values.
     * @param values The current ones, as in the other methods.
     */
    void before_change(const Values& values);

    /**
     * @brief The step @p snapshot_id was added after the current one, the undone ones are gone.
     */
    void on_step_added(size_t snapshot_id, const Values& values);

    /**
     * @brief Goes to the step @p snapshot_id.
     * @return The values to set, also those of printer groups which the step brings back.
     */
    Values on_step_selected(size_t snapshot_id, const Values& values);

private:
    struct Period
    {
        size_t first_snapshot_id{0};
        Value value;
    };

    struct PrinterGroup
    {
        std::vector<Period> periods;
        size_t current{0}; ///< index of a period
    };

    void remember(const Values& values);

    std::map<Domain::SelectionId, PrinterGroup> m_printer_groups;
    bool m_is_changing{false};
};

/// Colors of the extruders. The ones of a printer with more extruders are not forgotten.
using ExtruderColors = std::vector<std::string>;

/// Tool changes, pauses and G-codes of the layer slider, by bed. The ones of a deleted bed are not
/// forgotten.
using LayerCodes = std::map<Domain::SelectionId, std::optional<Domain::CustomGCode::Info>>;

extern template class PrinterGroupHistory<ExtruderColors>;
extern template class PrinterGroupHistory<LayerCodes>;

} // namespace Slic3r::App::Undo
