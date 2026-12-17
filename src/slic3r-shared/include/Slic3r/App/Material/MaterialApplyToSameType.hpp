#pragma once

#include <cstddef>
#include <string>

namespace Slic3r::Biz {
class ProjectInteractor;
} // namespace Slic3r::Biz

namespace Slic3r::App {

/**
 * @brief ColorSlicer: label of the button which puts the filament preset of @p slot_index on
 * the other extruders with the same filament type ("Apply to all PLA"), empty when no other
 * extruder can take it.
 */
std::string apply_material_to_same_type_label(
    const Biz::ProjectInteractor& project_interactor,
    size_t slot_index
);

/**
 * @brief ColorSlicer: selects the filament preset of @p slot_index on every other extruder whose
 * filament has the same type (PLA only on PLA, PETG only on PETG). Unsaved changes of the
 * filament have to be saved as a preset first; unsaved changes of the other extruders are
 * resolved as for any other switch of presets.
 */
void apply_material_to_same_type(Biz::ProjectInteractor& project_interactor, size_t slot_index);

} // namespace Slic3r::App
