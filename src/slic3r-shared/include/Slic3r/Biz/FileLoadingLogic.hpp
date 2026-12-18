#pragma once

#include "Slic3r/Domain/ConfigPack.hpp"
#include "Slic3r/Domain/ElementRef.hpp"
#include "Slic3r/Domain/Project.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/Domain/Preset/Bundle.hpp"
#include "Slic3r/Domain/TriangleMesh.hpp"
#include "Slic3r/Biz/FileOpen/FileLoadJob.hpp"
#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"
#include "Slic3r/Biz/Format/ObjColors.hpp"

#include <optional>
#include <string>
#include <vector>
#include <boost/filesystem/path.hpp>
#include <tl/expected.hpp>

namespace Slic3r::Biz {
class IMessageDialogProvider;
class ProjectInteractor;
namespace Scene { class SceneInteractor; }
} // namespace Slic3r::Biz

namespace Slic3r::Domain::Preset {
struct Bundle;
} // namespace Slic3r::Domain::Preset

namespace Slic3r::Domain {
class ConfigContainer;
} // namespace Slic3r::Domain

namespace Slic3r::Biz::FileLoadingLogic {

struct ProjectLoadData
{
    Domain::Project project;
    Domain::Preset::VendorBundles vendor_bundles;
};

/**
 * @brief Drops a bed texture and a bed model that are not on a local path from the printer
 * settings of a loaded project, unless a system or user printer preset of @p bundle refers to the
 * same file.
 *
 * The bed opens these files as soon as it is shown, which on Windows authenticates to the server
 * named by an UNC path. Opening a project shall not connect anywhere.
 *
 * @see Utils::is_local_path()
 */
void clear_remote_bed_files(Domain::ConfigPack& config_pack, const Domain::Preset::Bundle& bundle);

/**
 * Loading project from file.
 *
 * @note During loading, the file will be scanned for zero-volume objects.
 * Any found will be automatically removed, and the user will be notified.
 *
 * @param on_progress Optional, called when a loading stage starts. It may throw
 *                    FileOpen::FileLoadCancelled to stop the loading.
 */
ProjectLoadData load_file_as_project(
    const boost::filesystem::path& project_file_path,
    const Domain::Preset::Bundle& bundle,
    IMessageDialogProvider* dialog_provider,
    const FileOpen::FileLoadProgressFn& on_progress = {}
);

/**
 * @brief Geometry read from one source file, see read_files_for_import().
 */
struct ImportedFileData
{
    std::string file_name;
    boost::filesystem::path file_path;
    std::optional<Domain::TriangleMesh> mesh;
    std::optional<Domain::Model> model;
    bool geometry_only_3mf        = false;
    bool is_converted_from_inches = false;
    bool is_converted_from_meters = false;
    // Colors of a 3MF written by another application, see Loaded3MF::file_colors.
    std::vector<Format::ColorImport::Rgba> file_colors;
    // Colors of an OBJ (vertex colors / materials). Turned into a painted model once the mesh is processed.
    std::optional<Format::ObjColors::Coloring> obj_coloring;
};

/**
 * Result of importing source files into the scene graph.
 */
struct ImportToSceneResult {
    // Instance-level element refs of all newly added objects.
    Domain::ElementRefs instances;
    // True if at least one 3MF was loaded as geometry only.
    bool geometry_only_3mf = false;
};

struct ImportOptions {
    bool temporary_sources = false; ///< Imported objects keep no source path, reload from disk is disabled.
    /// "#RRGGBB" colors of the extruders of the project the files are added to.
    /// Colors of a 3MF or OBJ written by another application are mapped to the nearest of them.
    std::vector<std::string> extruder_colors;
    /// Material slots of the printer: the most extruders the colors may be mapped to.
    std::size_t slot_count = 1;
    /// The answer to the question whether a model that seems to be in meters or in inches
    /// is recalculated to millimeters. Without a value the dialog provider is asked.
    std::optional<bool> convert_units;
    /// The answer to the question whether several files loaded for a printer with more materials
    /// become one object with several parts. Without a value the dialog provider is asked.
    std::optional<bool> merge_into_one_object;
};

/**
 * @brief STEP import parameters from the app config, the app config is only accessed on the main
 * thread.
 */
struct StepImportSettings
{
    double linear_precision{0.};
    double angle_precision{0.};
    bool show_dialog{true};
    bool changed{false}; ///< Changed in the STEP import dialog, see store_step_import_settings().
};

/**
 * @return std::nullopt when there is no app config.
 */
std::optional<StepImportSettings> load_step_import_settings();

/**
 * @brief Stores the settings into the app config when they were changed.
 */
void store_step_import_settings(const StepImportSettings& settings);

/**
 * @brief Reads meshes (e.g., STL, OBJ) and complex models (e.g., 3MF) from multiple source files.
 *
 * It doesn't touch the scene nor the app config, so it can run in a job. Questions about unit
 * conversion, STEP parameters and multi-part objects are asked through the dialog provider.
 *
 * @param tool_count More tools allow to convert the files into one multi-part object.
 * @param step_settings Optional, STEP files are loaded with default parameters without them.
 *                      Updated when the user changes them in the STEP import dialog.
 * @param on_progress Optional, called before each file is read. It may throw
 *                    FileOpen::FileLoadCancelled to stop the reading.
 * @param options Its answers to the questions about the units and the object with several parts
 *                are used, a question without an answer is asked through the dialog provider.
 */
std::vector<ImportedFileData> read_files_for_import(
    const std::vector<boost::filesystem::path>& input_file_paths,
    int tool_count,
    IMessageDialogProvider* dialog_provider,
    StepImportSettings* step_settings,
    const FileOpen::FileLoadProgressFn& on_progress = {},
    const ImportOptions& options                    = {}
);

/**
 * @brief Inserts the files read by read_files_for_import() into the scene graph as new objects.
 */
ImportToSceneResult add_imported_files_to_scene(
    std::vector<ImportedFileData> data,
    Scene::SceneInteractor& scene_interactor,
    const Domain::Vec2d& bed_center,
    const ImportOptions& options = {}
);

/**
 * Colors of an OBJ file (vertex colors or materials of its .mtl) when it has more than one.
 * nullopt for every other file and for OBJ files without colors.
 */
std::optional<Domain::ImportedColors> peek_obj_colors(const boost::filesystem::path& file_path);

/**
 * Replaces the extruder / painting state s of every volume of the model with extruder_of_state[s - 1].
 * States past the end of extruder_of_state are left alone. All changes happen at once,
 * so the mapping may swap extruders.
 */
/// ColorSlicer: remap_model_extruders() for some objects only.
void remap_objects_extruders(
    const std::vector<Domain::ModelObject*>& objects,
    const std::vector<unsigned>& extruder_of_state
);

void remap_model_extruders(Domain::Model& model, const std::vector<unsigned>& extruder_of_state);

/**
 * Maps colors of a file onto the extruders of an existing project with
 * Format::ColorImport::assign_to_targets(): every color gets an extruder (1-based) of its own while
 * there are enough, otherwise the one with the nearest color. Extruders without a color are never chosen.
 * Without any usable target color the colors keep their order and are clamped to slot_count.
 *
 * @param target_hex_colors extruder_colour of the project, item i is the extruder i + 1.
 */
std::vector<unsigned> map_colors_to_extruders(
    const std::vector<Format::ColorImport::Rgba>& file_colors,
    const std::vector<std::string>& target_hex_colors,
    std::size_t slot_count
);

/**
 * Consumes Project::imported_colors(): the colors of the file become the colors of the first
 * extruders of the config container and the model is remapped to use them.
 * Meant to run once the project has its printer, before the colors are loaded to the UI.
 */
void apply_imported_colors(Domain::Project& project, Domain::ConfigContainer& config_container);

/** ColorSlicer: which extruders (1-based index - 1) the model prints with: object and volume
 *  extruders and multi-material painting. */
std::vector<bool> used_extruders(const Domain::Model& model, std::size_t slot_count);

/**
 * ColorSlicer: consumes Project::imported_plates(). Every plate of a file written by another slicer
 * becomes a bed of @p config_container, with its objects where they were on the plate (centered on
 * the bed when they do not fit). Does nothing when the printer group already has more than one bed.
 */
/// ColorSlicer: name of the user print preset made of the print settings of the 3MF @p path:
/// "3MF · <file name>", shortened, without the characters a file name cannot have.
std::string file_print_preset_name(const boost::filesystem::path& path);

/// ColorSlicer: an instance of a plate with the bed made for the plate.
struct PlacedPlateInstance
{
    Domain::ElementRef instance;
    Domain::BedRef bed;
};

/// @return Every instance of a plate with its bed, so instances which end off the bed (the
/// plate is larger than the bed) can be put back on it.
std::vector<PlacedPlateInstance> place_imported_plates(
    Domain::Project& project,
    const std::vector<Domain::ConfigContainer*>& container_of_plate
);

/**
 * ColorSlicer: printer group of every plate of a file written by another slicer, when its plates
 * print with different colors (plates with the same colors share a group). Empty when one printer
 * group is enough. Call before the colors are applied.
 */
std::vector<size_t> plate_color_groups(Domain::Project& project);

/**
 * ColorSlicer: like apply_imported_colors(), but every printer group gets the colors of its own
 * plates, so no plate loses a color to another one.
 */
void apply_imported_colors_by_group(
    Domain::Project& project,
    const std::vector<Domain::ConfigContainer*>& group_containers,
    const std::vector<size_t>& group_of_plate
);

/**
 * ColorSlicer: apply_imported_colors(), then the colors are arranged around the filaments loaded in
 * the printer (@p loaded_hex_colors, item i is extruder i + 1, empty = unknown) with
 * Format::ColorImport::plan_slots(): loaded filaments stay and get the matching colors, the other
 * colors go to the extruders without a known filament.
 *
 * @return Notification lines (filaments to load, colors that did not fit), empty when nothing to say.
 */
std::vector<std::string> apply_imported_colors_to_loaded(
    Domain::Project& project,
    Domain::ConfigContainer& config_container,
    const std::vector<std::string>& loaded_hex_colors
);

/**
 * @brief Adds the files read by read_files_for_import() into the selected object as volumes.
 * @return The added volumes.
 */
Domain::ElementRefs add_imported_volumes_to_selected_object(
    std::vector<ImportedFileData> data,
    const Domain::ModelVolumeType& type,
    Scene::SceneInteractor& scene_interactor
);

/**
 * Reads a 3D model from the specified input file and processes it.
 *
 * The input file may be a simple geometry file (e.g., STL, OBJ) or a more complex project file.
 * This function attempts to load the file, process its data, and construct a `Domain::Model` object.
 * If the file contains valid model data, a `Domain::Model` is returned. If it contains a valid mesh,
 * the mesh will be added to the model and default instances are created. If neither valid model nor mesh
 * data is found, an error message is returned instead.
 *
 * @param input_file A string specifying the path to the input file to be read and processed.
 * @return A `tl::expected` object containing the `Domain::Model` object on success, or an error string
 *         on failure.
 */
tl::expected<Domain::Model, std::string>
read_model_from_file(const std::string& input_file, IMessageDialogProvider* dialog_provider);

/**
 * @brief Scales the mesh to millimeters the same way as during the original import of its source.
 */
void apply_unit_conversion_from_source(
    Domain::TriangleMesh& mesh,
    const Domain::ModelVolume::Source& source
);

/**
 * Returns all file extensions that the slicer can import (projects and models).
 *
 * Extensions are lowercase and dot-prefixed (e.g. ".stl", ".3mf").
 * This is the single source of truth for importable formats; both
 * is_supported_file() and the Wildcards file-dialog strings are derived from it.
 */
const std::vector<std::string>& get_import_extensions();

/**
 * Checks if the given file is a project file.
 *
 * A project file is defined as a file with a ".3mf" extension.
 * The check is case-insensitive.
 *
 * @param input_file The name of the file to check.
 * @return True if the input_file has a ".3mf" extension, false otherwise.
 */
bool is_project_file(const std::string& input_file);

/**
 * Checks if the given file is a supported input file (project or model).
 *
 * Delegates to get_import_extensions() — no separate extension list to maintain.
 * The check is case-insensitive.
 *
 * @param input_file The name of the file to check.
 * @return True if the file can be loaded by the slicer, false otherwise.
 */
bool is_supported_file(const std::string& input_file);

bool is_archive_file(const std::string& input_file);

} // namespace Slic3r::Biz::FileLoadingLogic
