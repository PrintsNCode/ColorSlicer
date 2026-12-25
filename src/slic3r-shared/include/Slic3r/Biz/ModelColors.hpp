#pragma once

#include "Slic3r/Biz/ExtruderUsage.hpp"
#include "Slic3r/Domain/ModelVolume.hpp"
#include "Slic3r/Domain/SelectionId.hpp"

#include <initializer_list>
#include <vector>

namespace Slic3r::Domain {
class ConfigContainer;
class ModelObject;
class Project;
} // namespace Slic3r::Domain

namespace Slic3r::Biz {
class ExtruderInteractor;
class ProjectInteractor;
} // namespace Slic3r::Biz

namespace Slic3r::Biz::FileLoadingLogic {
struct ImportedFileData;
} // namespace Slic3r::Biz::FileLoadingLogic

namespace Slic3r::Biz::Preset {
class PresetInteractor;
} // namespace Slic3r::Biz::Preset

/**
 * ColorSlicer: which extruders of a printer group print the model, how to move the model to other
 * ones, and extruders for the colors of the files added to it.
 */
namespace Slic3r::Biz::ModelColors {

/**
 * @brief Objects which print with the extruders of the printer group and of no other one.
 */
std::vector<Domain::ModelObject*>
own_objects(Domain::Project& project, Domain::SelectionId config_container_id);

/**
 * @brief One flag per extruder of the printer group, set for the ones that print something: @p objects,
 * the tool changes of the beds or the supports. None without objects.
 *
 * ExtruderInteractor::used_extruders() has more of them: the extruder of the print settings also when
 * every object has its own one, and the one of an object also when all its parts have their own ones.
 */
std::vector<bool> printing_extruders(
    const Domain::ConfigContainer& config_container,
    const std::vector<Domain::ModelObject*>& objects
);

/**
 * @brief printing_extruders() of all the objects of the printer group, also the ones in several groups.
 */
std::vector<bool>
printing_extruders(Domain::Project& project, const Domain::ConfigContainer& config_container);

/**
 * @brief Moves whatever is printed with the extruders of the printer group to @p targets, all at once.
 *
 * Objects of other printer groups, or in several ones, stay. An object without an extruder gets its own
 * one, so the print settings are changed only when they print something with several extruders.
 */
void move_to_extruders(
    ProjectInteractor& project_interactor,
    Domain::SelectionId project_id,
    Domain::SelectionId config_container_id,
    const ExtruderTargets& targets
);

/**
 * @brief Extruders of the selected printer group that can be enabled at once: the ones of every list are
 * added to those of the previous lists while all of them share a print preset. Nozzles of very different
 * diameters share none, PrusaSlicer can not print with both.
 */
std::vector<bool> combine_extruders(
    const Preset::PresetInteractor& preset_interactor,
    std::initializer_list<std::vector<bool>> lists
);

/**
 * @brief The most of the extruders @p wanted that can be enabled at once, see combine_extruders().
 */
std::vector<bool> most_combined_extruders(
    const Preset::PresetInteractor& preset_interactor,
    const std::vector<bool>& wanted
);

/**
 * @brief Enables combine_extruders() of the lists in the selected printer group and disables the other ones.
 * @return The enabled extruders.
 */
std::vector<bool> enable_extruders(
    ProjectInteractor& project_interactor,
    std::initializer_list<std::vector<bool>> lists
);

/**
 * @brief Gives extruders of the selected printer group to the colors of the files that are going to be
 * added to it as objects, and enables them, see Format::ColorImport::plan_added_colors().
 *
 * The extruders in use keep their colors, the ones of an empty project get the colors of the files.
 * Undoing the step the files are added with brings the old colors back.
 *
 * @return True when some color got an extruder.
 */
bool assign_extruders(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData>& files
);

/**
 * @brief The same for files that are going to be added to an object as volumes of @p type.
 *
 * Only a file with one volume added as a part has colors: several volumes are merged into one, and the
 * other types of volumes are not printed.
 */
void assign_part_extruders(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData>& files,
    Domain::ModelVolumeType type
);

} // namespace Slic3r::Biz::ModelColors
