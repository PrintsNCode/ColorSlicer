#pragma once

#include "Slic3r/Biz/ExtruderUsage.hpp"
#include "Slic3r/Biz/IUndoProvider.hpp"
#include "Slic3r/Domain/BedRef.hpp"
#include "Slic3r/Domain/ElementRef.hpp"
#include "Slic3r/Domain/ModelVolume.hpp"
#include "Slic3r/Domain/SelectionId.hpp"

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Domain {
class ConfigContainer;
class ModelObject;
class Project;
} // namespace Slic3r::Domain

namespace Slic3r::Biz {
class ExtruderInteractor;
class IMessageDialogProvider;
class ProjectInteractor;
} // namespace Slic3r::Biz

namespace Slic3r::Biz::FileLoadingLogic {
struct ImportedFileData;
struct ImportOptions;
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
 * @brief The object is printed with the extruder of the print settings, at least a part of it.
 */
bool needs_extruder(const Domain::ModelObject& object);

/**
 * @brief One flag per extruder or color mix, set for the ones assigned to the objects or painted on them.
 */
std::vector<bool> used_states(const std::vector<Domain::ModelObject*>& objects, size_t count);

/// Where the files of assign_extruders() have to be added.
struct AddedFiles
{
    bool has_colors{false}; ///< Some color got an extruder.
    /// Printer group of every file.
    std::vector<Domain::SelectionId> printer_groups;
    /// Files without room for their colors in the selected printer group, they went to another one.
    std::vector<std::string> moved_files;
};

/**
 * @brief Gives extruders to the colors of the files that are going to be added as objects, and enables
 * them, so every model keeps its colors. See Format::ColorImport::plan_added_colors().
 *
 * The extruders that print something keep their colors, any other one may get a color of the files. A file
 * whose colors do not fit in the selected printer group goes to another one of the same printer, a new one
 * when none has room. A file with more colors than extruders is split into its objects.
 *
 * Undoing the step the files are added with brings the old colors back.
 */
AddedFiles assign_extruders(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData>& files
);

/// Objects added by add_files() or paste_objects().
struct AddedModels
{
    Domain::ElementRefs instances;
    bool geometry_only_3mf{false};
    bool has_colors{false}; ///< See AddedFiles.
    std::vector<std::string> moved_files; ///< See AddedFiles.
};

/**
 * @brief Adds the files as objects with the extruders of assign_extruders(), on @p bed or on the first bed
 * of the printer group their colors need, and arranges them. One undo step.
 */
AddedModels add_files(
    ProjectInteractor& project_interactor,
    std::vector<FileLoadingLogic::ImportedFileData> files,
    const Domain::BedRef& bed,
    const FileLoadingLogic::ImportOptions& options,
    IMessageDialogProvider* dialog_provider,
    UndoSnapshotType snapshot_type
);

/**
 * @brief Pastes objects of another project, or of another printer group, with their colors as add_files().
 * @return Nothing when they come from the printer group they are pasted into, or when one of the two does not
 * print with extruders. They are to be pasted as they are.
 */
std::optional<AddedModels> paste_objects(
    ProjectInteractor& project_interactor,
    Domain::SelectionId source_project_id,
    const Domain::ElementRefs& instances
);

/**
 * @brief For a model read without a project (command line): when it uses extruders the printer does not have,
 * its extruders become the first ones of the printer. Those without room print with the print settings.
 */
void fit_to_extruders(ProjectInteractor& project_interactor);

/**
 * @brief assign_extruders() for files that are going to be added to an object as volumes of @p type. They can not go
 * to another printer group: a color without room is printed with the nearest one.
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
