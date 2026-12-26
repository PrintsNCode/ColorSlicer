#pragma once

#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"

#include <vector>

namespace Slic3r {
struct Loaded3MF;
} // namespace Slic3r

namespace Slic3r::Domain {
class ConfigContainer;
} // namespace Slic3r::Domain

/**
 * ColorSlicer: colors of a PrusaSlicer project whose objects are added to another one.
 */
namespace Slic3r::Biz::ProjectFileColors {

/**
 * @brief Sets Loaded3MF::file_colors of a PrusaSlicer project, as if another application had written it.
 *
 * Its model refers to the extruders of its own printer. They mean other colors in the project the objects
 * are added to, so the colors have to travel with the objects:
 * - The color i is the one of the extruder i + 1, the color mixes follow with their blended color.
 * - An object without an extruder gets the one that prints it in the file.
 * - The colors of several printer groups become one list, the objects of every group refer to it.
 *
 * Files of other applications are left alone.
 */
void collect(Loaded3MF& loaded_3mf);

/**
 * @brief The same colors for a printer group of an open project: of its extruders, then of its color mixes.
 */
std::vector<Format::ColorImport::Rgba>
state_colors(const Domain::ConfigContainer& config_container);

} // namespace Slic3r::Biz::ProjectFileColors
