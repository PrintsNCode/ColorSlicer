#pragma once

#include "Slic3r/Biz/ExtruderUsage.hpp"
#include "Slic3r/Domain/Color.hpp"

#include <optional>
#include <string>
#include <vector>

#include <tl/expected.hpp>

namespace Slic3r::Biz {
class ProjectInteractor;
} // namespace Slic3r::Biz

/**
 * @brief Sets the extruders of the selected printer group to the filaments loaded in the selected
 * Prusa Connect printer and moves the colors of the model to them.
 */
namespace Slic3r::Biz::ColorSyncLogic {

struct ColorSync
{
    /// By extruder, without a value when the printer reports no color for it.
    std::vector<std::optional<Domain::ColorRGB>> loaded_colors;
    std::vector<Domain::ColorRGB> project_colors; ///< by extruder
    std::vector<ExtruderUsage> usages; ///< of all the extruders in use
    /// The proposed extruder for every one in use, the one with the most similar loaded filament.
    ExtruderTargets targets;
};

/**
 * @brief Reads the filaments loaded in the printer and proposes the extruders for the colors of
 * the project. The materials of other types than the loaded ones are selected, the colors and the
 * model are not changed.
 *
 * @return Error for the user when the printer or the colors are not known, empty when the user
 *         cancelled the change of the materials.
 */
tl::expected<ColorSync, std::string> prepare(ProjectInteractor& project_interactor);

/**
 * @brief Color of the extruder after the synchronization.
 *
 * It is the loaded one. An extruder without it gets the color it is going to print.
 */
Domain::ColorRGB
synced_color(const ColorSync& sync, const ExtruderTargets& targets, unsigned int extruder_id);

/**
 * @brief Tells whether the filament loaded in the target can stand for the color of the extruder.
 */
bool is_similar(const ColorSync& sync, unsigned int extruder_id, unsigned int target_id);

/**
 * @brief Moves the model to the targets, sets the colors and enables the extruders which are
 * loaded or used.
 */
void
apply(ProjectInteractor& project_interactor, const ColorSync& sync, const ExtruderTargets& targets);

} // namespace Slic3r::Biz::ColorSyncLogic
