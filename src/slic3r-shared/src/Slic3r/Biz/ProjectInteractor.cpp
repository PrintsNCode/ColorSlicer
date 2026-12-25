#include "Slic3r/Biz/Format/3mf/ForeignPrint.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"

#include <chrono>
#include <Slic3r/Assert.hpp>
#include <Slic3r/Domain/Workbench.hpp>
#include <Slic3r/Domain/Project.hpp>
#include <Slic3r/Domain/Bed.hpp>
#include "Slic3r/Domain/ConfigPack.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/Domain/Preset/SelectedPreset.hpp"

#include "Slic3r/Biz/ObjectList/ObjectListInteractor.hpp"

#include "Slic3r/Biz/ISelectedProjectChangedListener.hpp"
#include "Slic3r/Biz/IConfigContainerListChangedListener.hpp"
#include "Slic3r/Biz/IProjectsChangedListener.hpp"
#include "Slic3r/Biz/IMessageDialogProvider.hpp"
#include "Slic3r/Biz/UserAccount/ConnectUtils.hpp"
#include "Slic3r/Biz/Platform/JobManager/JobManager.hpp"
#include "Slic3r/Biz/FileLoadingLogic.hpp"
#include "Slic3r/Biz/FitToBed.hpp"
#include "Slic3r/Biz/FileOpen/FileLoadJob.hpp"
#include "Slic3r/Biz/MainThreadDialogProvider.hpp"
#include "Slic3r/Biz/Scene/BedFactory.hpp"
#include "Slic3r/Biz/Algorithms/Point.hpp"
#include "Slic3r/Biz/Algorithms/TriangleSelector.hpp"
#include "Slic3r/Biz/Utils/SetDiff.hpp"
#include "Slic3r/Domain/ModelVolume.hpp"
#include "Slic3r/Domain/TriangleSelector.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>

#include "Slic3r/Directories.hpp"

#include <Slic3r/Biz/I18N.hpp> // translations
#include <boost/filesystem/path.hpp>
#include <tracy/Tracy.hpp>

using Slic3r::Domain::ConfigContainer;
using Slic3r::Domain::ConfigItem;
using Slic3r::Domain::ConfigPack;
using Slic3r::Domain::ConfigPackFDM;
using Slic3r::Domain::ConfigPackSLA;
using Slic3r::Domain::ElementRefs;
using Slic3r::Domain::ModelObject;
using Slic3r::Domain::ModelVolume;
using Slic3r::Domain::PrinterTechnology;
using Slic3r::Domain::Project;
using Slic3r::Domain::SelectionId;
using Slic3r::Domain::VirtualExtruder;
using Slic3r::Domain::VirtualExtruders;
using Slic3r::Domain::Preset::SelectedPreset;
using Slic3r::Domain::Preset::SelectedPresetMetadata;
using Slic3r::Domain::TriangleSelector::TRIANGLE_STATE_TYPE_COUNT;
using Slic3r::Domain::TriangleSelector::TriangleStateType;

namespace Slic3r::Biz {

void ProjectInteractor::wire_object_list_interactor()
{
    ObjectList::ObjectListInteractor& oli =
    m_scene_interactor.object_list_interactor();

    add_listener<IProjectsChangedListener>(&oli);
    add_listener<IConfigContainerListChangedListener>(&oli);

    oli.bind_project_interactor(*this);
}

Domain::SelectionId ProjectInteractor::Selection::config_container_id() const
{
    if (project_id == Domain::INVALID_ID)
        return Domain::INVALID_ID;
    auto it = project_config_container.find(project_id);
    if (it == project_config_container.end())
        return Domain::INVALID_ID;
    return it->second;
}

void ProjectInteractor::Selection::set_config_container_id(Domain::SelectionId container_id)
{
    project_config_container[project_id] = container_id;
}

const Domain::Project& ProjectInteractor::selected_project() const
{
    ASSERT(m_selection.project_id != Domain::INVALID_ID);
    return m_workbench.project(m_selection.project_id);
}

bool ProjectInteractor::selected_project_is_empty() const
{
    return selected_project().model().objects.empty()
        && !m_projects_with_file_reads.contains(m_selection.project_id);
}

Domain::Project& ProjectInteractor::selected_project()
{
    ASSERT(m_selection.project_id != Domain::INVALID_ID);
    return m_workbench.project(m_selection.project_id);
}

bool ProjectInteractor::project_exists(size_t project_id) const {
    for (const auto& [id,_] : m_workbench.projects()) {
        if (id == project_id)
            return true;
    }
    return false;
}

const Domain::Project& ProjectInteractor::project(size_t project_id) const {
    ASSERT(project_exists(project_id));
    return m_workbench.project(project_id);
}

Domain::Project& ProjectInteractor::project(size_t project_id)
{
    ASSERT(project_exists(project_id));
    return m_workbench.project(project_id);
}

void ProjectInteractor::initialize_bed(Domain::SelectionId project_id, Domain::SelectionId config_container_id,
    Domain::BedContainer& bed_container)
{
    Domain::Project& project{ m_workbench.project(project_id) };
    Domain::ConfigContainer* config_container = project.find_config_container(config_container_id);
    DEBUG_ASSERT(config_container != nullptr);
    Domain::Bed& bed{ 
        Scene::get_or_create_bed(
            bed_container, *config_container, resources_dir(), project_id, config_container_id,
            [this](Domain::SelectionId project_id, Domain::SelectionId config_container_id) {
                return m_preset_interactor.system_preset_bed_shape(project_id, config_container_id);
            }
        )
    };
    config_container->set_bed(bed);
    m_scene_interactor.add_bed_instance(config_container_id);
}

Domain::SelectionId ProjectInteractor::new_project()
{
    return new_project_with_modification([](auto& _){});
}

Domain::SelectionId ProjectInteractor::new_project_with_modification(
    const std::function<void(Domain::Project&)>& modifier
)
{
    Domain::Project project;

    project.config_containers().emplace_back(std::make_unique<Domain::ConfigContainer>());
    auto& config_container = *project.config_containers().front();
    Domain::SelectionId project_id;
    {
        InvokeLaterBag bag;
        project_id = add_project(std::move(project), bag);
        m_preset_interactor.initialize_config_container_with_default(config_container);

        Domain::Project& added_project{m_workbench.project(project_id)};
        initialize_bed(project_id, config_container.id().id, added_project.bed_container());

        modifier(added_project);
        m_scene_interactor.prepare_added_project(project_id);
    }
    invoke_listeners<IProjectsChangedListener>([project_id](auto* l) {
        l->on_project_loaded(project_id);
    });

    return project_id;
}

tl::expected<SelectionId, std::string> ProjectInteractor::do_load_project(
    FileLoadingLogic::ProjectLoadData&& result,
    const std::optional<boost::filesystem::path>& project_file_path
)
{
    // ColorSlicer: user print preset made of the print settings of a foreign file, if any.
    std::string file_print_preset_name;
    const auto report_error = [this](const std::string& description) -> tl::unexpected<std::string>
    {
        report_file_load_failure(description);
        return tl::unexpected<std::string>{description};
    };

    if (result.project.config_containers().empty() && result.project.model().objects.empty()
        && !result.project.imported_colors().has_value()) {
        return report_error(Biz::_u8L("Loading file failed: The loaded project is empty."));
    }

    // ColorSlicer: a file keeps its own colors when it is opened. The colors of the printer replace
    // them only with "Sync colors from printer" (PhysicalPrinterInteractor::sync_colors_with_printer).
    const std::vector<std::string> loaded_colors;

    SelectionId project_id;
    {
        InvokeLaterBag bag;
        const SelectionId original_project_id = m_selection.project_id;
        project_id                            = this->add_project(std::move(result.project), bag);
        Project& added_project{m_workbench.project(project_id)};

        m_preset_interactor
            .load_vendor_bundle_from_3mf(project_id, std::move(result.vendor_bundles));
        for (std::unique_ptr<ConfigContainer>& config_container : added_project.config_containers())
        {
            const tl::expected<void, std::string> result =
                m_preset_interactor.load_selected_preset_from_3mf(
                    project_id,
                    config_container->mutable_selected_preset()
                );
            if (!result.has_value()) {
                // clean up project state
                this->select_project(original_project_id);
                this->remove_project(project_id);

                // invoke error listener and quit
                return report_error(result.error());
            }
        }
        m_physical_printer_interactor.load_physical_printers_from_3mf(project_id);

        // ColorSlicer: plates of another slicer with different colors get a printer group each, so
        // every bed keeps its own colors (8 per group) and syncing one group leaves the others.
        std::vector<size_t> group_of_plate;
        std::vector<ConfigContainer*> group_containers;
        if (added_project.config_containers().empty()) {
            const bool many_colors = added_project.imported_colors().has_value()
                && std::count(added_project.imported_colors()->used.begin(), added_project.imported_colors()->used.end(), true) > 1;
            const std::string printer_name = many_colors ? std::string("Prusa CORE One INDX") : std::string{};
            group_of_plate = FileLoadingLogic::plate_color_groups(added_project);
            const size_t group_count = group_of_plate.empty() ?
                1 :
                *std::ranges::max_element(group_of_plate) + 1;
            for (size_t g = 0; g < group_count; ++g) {
                added_project.config_containers().emplace_back(std::make_unique<ConfigContainer>());
                ConfigContainer* config_container = added_project.config_containers().back().get();
                m_preset_interactor.initialize_config_container_with_default(*config_container, printer_name);
                group_containers.push_back(config_container);
            }
            if (group_count > 1) {
                SPDLOG_INFO("Plates with different colors: {} printer groups", group_count);
            }
        }

        // Colors of a file written by another application become the colors of the extruders.
        std::vector<std::string> color_warnings;
        if (group_containers.size() > 1) {
            FileLoadingLogic::apply_imported_colors_by_group(added_project, group_containers, group_of_plate);
        } else {
            color_warnings = FileLoadingLogic::apply_imported_colors_to_loaded(
                added_project,
                *added_project.config_containers().front(),
                loaded_colors
            );
        }
        if (!color_warnings.empty()) {
            std::string text;
            for (const std::string& line : color_warnings)
                text += (text.empty() ? "" : "\n") + line;
            m_physical_printer_interactor.printer_preset_selector().warn(text);
        }

        // Print settings of a file written by another application: written over the selected
        // print preset of every printer group (as before), then saved as the user preset
        // "3MF · <file>" (below, once the project is loaded), so they show in the list of print
        // presets with the name of the file and the PrusaSlicer preset stays as it is, to compare.
        // They are kept for the 3MF settings dialog too.
        if (!added_project.imported_print_settings().empty()) {
            const size_t containers = std::max<size_t>(group_containers.size(), 1);
            size_t applied = 0;
            for (size_t g = 0; g < containers; ++g) {
                const auto print_report = Slic3r::Biz::Format::ForeignPrint::apply(
                    group_containers.empty() ? *added_project.config_containers().front() : *group_containers[g],
                    added_project.imported_print_settings()
                );
                applied = std::max(applied, print_report.applied.size());
            }
            added_project.file_print_settings() = added_project.imported_print_settings();
            added_project.imported_print_settings().clear();
            if (applied > 0 && project_file_path.has_value()) {
                file_print_preset_name = FileLoadingLogic::file_print_preset_name(*project_file_path);
            }
            SPDLOG_INFO("3MF print settings: {} kept, {} differ from the preset", added_project.file_print_settings().size(), applied);
        }

        m_extruder_interactor.enable_used_extruders(project_id);
        m_preset_interactor.disable_uncombinable_extruders(project_id);

        for (std::unique_ptr<ConfigContainer>& config_container : added_project.config_containers())
        {
            if (config_container->bed_instances().empty()) {
                this->initialize_bed(
                    project_id,
                    config_container->id().id,
                    added_project.bed_container()
                );
            }
        }

        // ColorSlicer: every plate of a file written by another slicer becomes a bed, with its objects.
        std::vector<std::pair<Domain::ElementRef, Domain::BedRef>> bed_of_plate_instance;
        const bool had_plates = added_project.imported_plates().has_value();
        if (had_plates) {
            std::vector<ConfigContainer*> container_of_plate(
                added_project.imported_plates()->instances.size(),
                added_project.config_containers().front().get()
            );
            if (group_containers.size() > 1) {
                for (size_t p = 0; p < container_of_plate.size() && p < group_of_plate.size(); ++p) {
                    container_of_plate[p] = group_containers[std::min(group_of_plate[p], group_containers.size() - 1)];
                }
            }
            for (const auto& placed :
                 FileLoadingLogic::place_imported_plates(added_project, container_of_plate))
            {
                bed_of_plate_instance.emplace_back(placed.instance, placed.bed);
            }
        }

        // Ensure bed selection is valid for the config container.
        const ConfigContainer& config_container{*added_project.config_containers().front()};
        m_scene_interactor.bed_selection().select_one(
            {config_container.id().id, config_container.bed_instances().front()->id().id},
            Scene::CameraActionOnBedSelection::CenterOnBed
        );

        this->do_select_config_container(added_project.config_containers().front()->id().id);

        m_scene_interactor.prepare_added_project(project_id);

        // ColorSlicer: objects left on no bed go back on one: an object of a plate of another
        // slicer on the bed of its plate (the plate was larger than the bed), others on the first
        // bed (objects off the plates, Blender exports far from the origin); larger than the bed
        // they are scaled down after asking. A PrusaSlicer project with some object on a bed
        // keeps its layout.
        FitToBed::put_loaded_instances_on_beds(
            *this,
            project_id,
            bed_of_plate_instance,
            {config_container.id().id, config_container.bed_instances().front()->id().id},
            had_plates,
            m_dialog_provider
        );

        if (project_file_path.has_value()) {
            this->set_project_dir(project_id, project_file_path.value());
        }
    }

    // ColorSlicer: the print settings of the file as a user print preset named after it.
    if (!file_print_preset_name.empty() && selected_project_id() == project_id) {
        SPDLOG_INFO("3MF print settings saved as the print preset \"{}\"", file_print_preset_name);
        m_preset_interactor.save_user_print_preset_as(file_print_preset_name);
    }

    invoke_listeners<IProjectsChangedListener>([project_id](auto* l)
                                               { l->on_project_loaded(project_id); });

    return project_id;
}

namespace {

/**
 * @brief Each file takes the same share, its stages start at fixed offsets within the share.
 */
double file_load_progress(
    FileOpen::FileLoadStage stage,
    const FileOpen::FileLoadProgressPayload& payload
)
{
    const double stage_offset{
        stage == FileOpen::FileLoadStage::Reading      ? 0.1
        : stage == FileOpen::FileLoadStage::Converting ? 0.7
                                                       : 0.9
    };
    return (static_cast<double>(payload.file_index) + stage_offset)
        / static_cast<double>(std::max<size_t>(payload.file_count, 1));
}

/**
 * @brief Reports stages of a file loading job to its tracker.
 *
 * It throws FileLoadCancelled when the job is asked to stop.
 */
FileOpen::FileLoadProgressFn make_file_load_progress_fn(
    const Biz::JThread::StopToken& stop_token,
    Platform::JobManager::ProgressTracker& progress_tracker
)
{
    return [&stop_token, &progress_tracker](
               FileOpen::FileLoadStage stage,
               const FileOpen::FileLoadProgressPayload& payload
           )
    {
        if (stop_token.stop_requested()) {
            throw FileOpen::FileLoadCancelled{};
        }
        progress_tracker.set_progress_detail({static_cast<int>(stage), payload});
        progress_tracker.set(Domain::Percentage{file_load_progress(stage, payload)});
    };
}

/**
 * @return Provider which shows the dialogs on the main thread, empty without a provider.
 */
std::optional<MainThreadDialogProvider> make_job_dialog_provider(
    IMessageDialogProvider* dialog_provider,
    Platform::IMainThreadDispatcher& dispatcher,
    const Biz::JThread::StopToken& stop_token
)
{
    if (dialog_provider == nullptr) {
        return std::nullopt;
    }
    return std::make_optional<MainThreadDialogProvider>(*dialog_provider, dispatcher, stop_token);
}

/**
 * @param batch_index Order of the project in a batch of projects loaded one by one.
 * @param batch_count Count of the projects in the batch, 1 for a single project.
 */
FileLoadingLogic::ProjectLoadData load_project_job(
    Biz::JThread::StopToken stop_token,
    Platform::IMainThreadDispatcher& dispatcher,
    Platform::JobManager::ProgressTracker progress_tracker,
    const boost::filesystem::path& file_path,
    const Domain::Preset::Bundle& preset_bundle,
    IMessageDialogProvider* dialog_provider,
    size_t batch_index,
    size_t batch_count
)
{
    std::optional<MainThreadDialogProvider> job_dialog_provider{
        make_job_dialog_provider(dialog_provider, dispatcher, stop_token)
    };
    const FileOpen::FileLoadProgressFn report_progress{
        [report = make_file_load_progress_fn(stop_token, progress_tracker), batch_index, batch_count](
            FileOpen::FileLoadStage stage,
            const FileOpen::FileLoadProgressPayload& payload
        ) { report(stage, {payload.file_name, batch_index, batch_count}); }
    };

    auto project{FileLoadingLogic::load_file_as_project(
        file_path,
        preset_bundle,
        job_dialog_provider ? &*job_dialog_provider : nullptr,
        report_progress
    )};
    report_progress(FileOpen::FileLoadStage::AddingToScene, {file_path.filename().string()});
    return project;
}

/**
 * @brief STEP import settings shared by a job, which may change them, and its result handlers,
 * which store them on the main thread.
 */
using SharedStepImportSettings = std::shared_ptr<std::optional<FileLoadingLogic::StepImportSettings>>;

SharedStepImportSettings make_shared_step_import_settings()
{
    return std::make_shared<std::optional<FileLoadingLogic::StepImportSettings>>(
        FileLoadingLogic::load_step_import_settings()
    );
}

void store_shared_step_import_settings(const SharedStepImportSettings& step_settings)
{
    if (step_settings->has_value()) {
        FileLoadingLogic::store_step_import_settings(step_settings->value());
    }
}

std::vector<FileLoadingLogic::ImportedFileData> read_files_job(
    Biz::JThread::StopToken stop_token,
    Platform::IMainThreadDispatcher& dispatcher,
    Platform::JobManager::ProgressTracker progress_tracker,
    const std::vector<boost::filesystem::path>& paths,
    int tool_count,
    IMessageDialogProvider* dialog_provider,
    const SharedStepImportSettings& step_settings,
    const FileLoadingLogic::ImportOptions& import_options
)
{
    std::optional<MainThreadDialogProvider> job_dialog_provider{
        make_job_dialog_provider(dialog_provider, dispatcher, stop_token)
    };
    const FileOpen::FileLoadProgressFn report_progress{
        make_file_load_progress_fn(stop_token, progress_tracker)
    };

    std::vector<FileLoadingLogic::ImportedFileData> data{FileLoadingLogic::read_files_for_import(
        paths,
        tool_count,
        job_dialog_provider ? &*job_dialog_provider : nullptr,
        step_settings->has_value() ? &step_settings->value() : nullptr,
        report_progress,
        import_options
    )};
    report_progress(
        FileOpen::FileLoadStage::AddingToScene,
        {paths.size() == 1 ? paths.front().filename().string() : std::string{},
         paths.size() - 1,
         paths.size()}
    );
    return data;
}

} // namespace

void ProjectInteractor::load_project(
    const boost::filesystem::path& file_path,
    EmptyProjectAction empty_project_action,
    bool temporary_file,
    FileOpen::FileLoadDoneFn on_done
)
{
    load_project(
        file_path,
        empty_project_action,
        temporary_file,
        std::move(on_done),
        m_dialog_provider
    );
}

std::string ProjectInteractor::load_project(
    const boost::filesystem::path& file_path,
    EmptyProjectAction empty_project_action,
    bool temporary_file,
    FileOpen::FileLoadDoneFn on_done,
    IMessageDialogProvider* dialog_provider
)
{
    invoke_listeners<IProjectsChangedListener>([](IProjectsChangedListener* l) {
        l->on_file_load_started();
    });

    auto on_result{[this, file_path, empty_project_action, temporary_file, on_done](FileLoadingLogic::ProjectLoadData&& result)
    {
        FileOpen::FileLoadResult file_result{FileOpen::FileLoadResult::Failed};
        try {
            const SelectionId previous_project_id = m_selection.project_id;
            const bool replace_previous_project = empty_project_action == EmptyProjectAction::Replace
                && selected_project_is_empty();

            if (temporary_file) {
                const std::string name = result.project.file_name();
                result.project.set_file_path({});
                result.project.set_file_name(name);
            }

            const tl::expected<SelectionId, std::string> loaded = this->do_load_project(
                std::move(result),
                temporary_file ? std::nullopt : std::make_optional(file_path)
            );
            if (loaded.has_value()) {
                file_result = FileOpen::FileLoadResult::Loaded;
                if (replace_previous_project) {
                    this->remove_project(previous_project_id);
                }
            }
        } catch (const std::exception& e) {
            report_file_load_failure(fmt::format("Loading file failed: {}", e.what()));
        }
        if (on_done) {
            on_done(file_result);
        }
    }};

    auto on_error{[this, on_done](std::exception_ptr eptr)
                  {
                      const FileOpen::FileLoadResult result{handle_file_load_job_exception(eptr)};
                      if (on_done) {
                          on_done(result);
                      }
                  }};

    const std::string job_name{next_file_load_job_name("project")};
    Platform::PlatformServices::instance()
        .job_manager()
        .create_job(
            job_name,
            // TODO: preset_bundle may change, making its copy wouldn't help
            [&preset_bundle = m_workbench.preset_bundle(), dialog_provider](
                Biz::JThread::StopToken stop_token,
                Platform::IMainThreadDispatcher& dispatcher,
                Platform::JobManager::ProgressTracker progress_tracker,
                const boost::filesystem::path file_path
            ) -> FileLoadingLogic::ProjectLoadData
            {
                return load_project_job(
                    stop_token,
                    dispatcher,
                    std::move(progress_tracker),
                    file_path,
                    preset_bundle,
                    dialog_provider,
                    0,
                    1
                );
            },
            file_path
        )
        .on_result(on_result)
        .on_exception(on_error)
        .start();
    return job_name;
}

void ProjectInteractor::load_projects(
    const std::vector<boost::filesystem::path>& file_paths,
    bool restored_projects
)
{
    struct State
    {
        std::deque<boost::filesystem::path> queue;
        std::list<boost::filesystem::path> restored;
        std::function<void()> next;
        size_t count{0};
    };

    auto state = std::make_shared<State>();
    state->queue.assign(file_paths.begin(), file_paths.end());
    state->count = file_paths.size();

    state->next = [this, state, restored_projects]
    {
        if (state->queue.empty()) {
            if (restored_projects) {
                for (const boost::filesystem::path& restored : state->restored) {
                    boost::system::error_code ec;
                    if (!boost::filesystem::remove(restored, ec)) {
                        SPDLOG_WARN(
                            "Could not remove restored backup {}: {}",
                            restored.string(),
                            ec ? ec.message() : "not found"
                        );
                    }
                }
            }
            return;
        }

        const boost::filesystem::path file_path = std::move(state->queue.front());
        state->queue.pop_front();
        const size_t batch_index{state->count - state->queue.size() - 1};

        Platform::PlatformServices::instance()
            .job_manager()
            .create_job(
                next_file_load_job_name("project"),
                [&preset_bundle = m_workbench.preset_bundle(),
                 dialog_provider = m_dialog_provider,
                 batch_index,
                 batch_count = state->count](
                    Biz::JThread::StopToken stop_token,
                    Platform::IMainThreadDispatcher& dispatcher,
                    Platform::JobManager::ProgressTracker progress_tracker,
                    boost::filesystem::path file_path
                )
                {
                    return load_project_job(
                        stop_token,
                        dispatcher,
                        std::move(progress_tracker),
                        file_path,
                        preset_bundle,
                        dialog_provider,
                        batch_index,
                        batch_count
                    );
                },
                file_path
            )
            .on_result(
                [this, state, restored_projects, file_path](
                    FileLoadingLogic::ProjectLoadData result
                )
                {
                    if (restored_projects) {
                        auto name = result.project.file_name();

                        if (const auto first = name.find('_'); first != std::string::npos) {
                            if (const auto second = name.find('_', first + 1);
                                second != std::string::npos) {
                                name.erase(0, second + 1);
                            }
                        }

                        const std::string suffix = Biz::_u8L("(restored)");
                        if (!name.ends_with(suffix)) {
                            name.append(suffix);
                        }
                        result.project.set_file_name(name);

                        state->restored.push_back(file_path);
                    }

                    // The job ends only after this returns, a throw would keep the loading dialog open.
                    try {
                        const tl::expected<SelectionId, std::string> loaded =
                            do_load_project(std::move(result), {});
                        if (restored_projects && loaded) {
                            m_backup_store.invalidate_backup(*loaded);
                        }
                    } catch (const std::exception& e) {
                        report_file_load_failure(fmt::format("Loading file failed: {}", e.what()));
                    }
                    state->next();
                }
            )
            .on_exception(
                [this, state](std::exception_ptr eptr)
                {
                    if (handle_file_load_job_exception(eptr) == FileOpen::FileLoadResult::Cancelled)
                    {
                        // Backups of the projects which weren't loaded stay for the next recovery.
                        state->queue.clear();
                    }
                    state->next();
                }
            )
            .start();
    };

    state->next();
}

tl::expected<SelectionId, std::string> ProjectInteractor::new_project_with_preset(
    const SelectedPresetMetadata& preset_metadata,
    const ConfigPack& config_pack
)
{
    FileLoadingLogic::ProjectLoadData result;
    result.project.config_containers().emplace_back(std::make_unique<ConfigContainer>());
    ConfigContainer& config_container = *result.project.config_containers().front();

    config_container.mutable_selected_preset() = SelectedPreset::make(preset_metadata, config_pack);
    if (const ConfigPackFDM* config_pack_fdm = std::get_if<ConfigPackFDM>(&config_pack)) {
        config_container.project_settings() = config_pack_fdm->project;
    } else if (const ConfigPackSLA* config_pack_sla = std::get_if<ConfigPackSLA>(&config_pack)) {
        config_container.sla_project_settings() = config_pack_sla->sla_project_settings;
    }

    return do_load_project(std::move(result));
}

namespace {
std::string get_file_name(const std::string& file_path)
{
    size_t pos_last_delimiter = file_path.find_last_of("/\\");
    size_t pos_point = file_path.find_last_of('.');
    size_t offset = pos_last_delimiter + 1;
    size_t count = pos_point - pos_last_delimiter - 1;
    return file_path.substr(offset, count);
}
using SvgFile = Domain::EmbossShape::SvgFile;
using SvgFiles = std::vector<SvgFile*>;
std::string create_unique_3mf_filepath(const std::string& file, const SvgFiles svgs)
{
    // const std::string MODEL_FOLDER = "3D/"; // copy from file 3mf.cpp
    std::string path_in_3mf = "3D/" + file + ".svg";
    size_t suffix_number = 0;
    bool is_unique = false;
    do {
        is_unique = true;
        path_in_3mf = "3D/" + file + ((suffix_number++) ? ("_" + std::to_string(suffix_number)) : "") + ".svg";
        for (SvgFile* svgfile : svgs) {
            if (svgfile->path_in_3mf.empty())
                continue;
            if (svgfile->path_in_3mf.compare(path_in_3mf) == 0) {
                is_unique = false;
                break;
            }
        }
    } while (!is_unique);
    return path_in_3mf;
}

bool set_by_local_path(SvgFile& svg, const SvgFiles& svgs)
{
    // Try to find already used svg file
    for (SvgFile* svg_ : svgs) {
        if (svg_->path_in_3mf.empty())
            continue;
        if (svg.path.compare(svg_->path) == 0) {
            svg.path_in_3mf = svg_->path_in_3mf;
            return true;
        }
    }
    return false;
}

/**
    @brief Function to secure private data before store to 3mf
    @param model    - Data(also private) to clean before publishing
    @param messager - Ability to polite ask users
**/
void publish(Domain::Model& model, IMessageDialogProvider* messager) {

    // SVG file publishing
    bool exist_new_svg = false;
    SvgFiles svgs;
    for (Domain::ModelObject* mo : model.objects) {
        for (Domain::ModelVolume* mv : mo->volumes) {
            if (!mv->emboss_shape.has_value())
                continue; // do not contain emboss shape
            if (!mv->emboss_shape->svg_file.has_value())
                continue; // do not contain svg file
            SvgFile* svg = &(*mv->emboss_shape->svg_file);
            if (svg->file_data == nullptr)
                continue; // Nothing to store, e.g. the SVG was missing in the loaded project (PD-31239).
            if (svg->path_in_3mf.empty())
                exist_new_svg = true;
            svgs.push_back(svg);
        }
    }

    if (exist_new_svg && messager != nullptr) {
        std::string message_title = Biz::_u8L("SVG file obfuscate");
        std::string message_text = Biz::_u8L("Are you sure you want to store original SVGs with their local paths into the 3MF file ? \n"
            "If you hit 'NO', all SVGs in the project will not be editable any more.");
        IMessageDialogProvider::YesNoCallback callback = [&model](bool answer) {
            if (answer == false) {
                for (Domain::ModelObject* mo : model.objects) {
                    for (Domain::ModelVolume* mv : mo->volumes) {
                        if (mv->emboss_shape.has_value() &&
                            mv->emboss_shape->svg_file.has_value() &&
                            mv->emboss_shape->svg_file->path_in_3mf.empty()) {
                            mv->emboss_shape.reset(); // became regular volume
                        }
                    }
                }
            }
        };
        messager->show_yesno_dialog(message_title, message_text, callback);
    }

    for (SvgFile* svgfile : svgs) {
        if (!svgfile->path_in_3mf.empty())
            continue; // already suggested path (previous save)
        // create unique name for svgs, when local path differ
        std::string filename = "unknown";
        if (!svgfile->path.empty()) {
            if (set_by_local_path(*svgfile, svgs))
                continue;
            // check whether original filename is already in:
            filename = get_file_name(svgfile->path);
        }
        svgfile->path_in_3mf = create_unique_3mf_filepath(filename, svgs);
    }
}
}

tl::expected<void, std::string> ProjectInteractor::save_selected_project(
    const boost::filesystem::path& file_path,
    const Store3mfParam& params
)
{
    return save_project(selected_project_id(), file_path, params);
}

tl::expected<void, std::string> ProjectInteractor::save_project(
    Domain::SelectionId project_id,
    const boost::filesystem::path& file_path,
    const Store3mfParam& params
)
{
    return save_project(project_id, file_path, params, m_dialog_provider);
}

tl::expected<void, std::string> ProjectInteractor::save_project(
    Domain::SelectionId project_id,
    const boost::filesystem::path& file_path,
    const Store3mfParam& params,
    IMessageDialogProvider* dialog_provider
)
{
    Domain::Project& project = m_workbench.project(project_id);
    project.increment_version();
    publish(project.model(), dialog_provider);
    try {
        store_3mf(file_path.string(), project, params);
    } catch (const Store3mfException& e) {
        SPDLOG_ERROR("Saving project to {} failed: {}", file_path.string(), e.what());
        invoke_listeners<IProjectsChangedListener>([&e](auto* l) { l->on_project_save_failed(e.what()); });
        return tl::unexpected<std::string>{e.what()};
    }

    project.set_file_path(file_path);
    project.directory_storage().set_project_dir(file_path);

    invoke_listeners<IProjectsChangedListener>(
        [this, project_id](auto* l)
        {
            l->on_project_changed(project_id);
            l->on_project_saved(project_id);
        }
    );

    return {};
}

void ProjectInteractor::select_project(Domain::SelectionId project_id)
{
    if (project_id != m_selection.project_id) {
        {
            InvokeLaterBag bag;
            do_select_project(project_id, bag);
        }

        if (m_selection.config_container_id() == Domain::INVALID_ID) {
            const auto& projects         = m_workbench.projects();
            const auto& config_container = projects.at(project_id).config_containers().front();
            const Domain::SelectionId first_container_id = config_container->id().id;
            do_select_config_container(first_container_id);
        } else {
            // TODO: remove this once the right side panel elements are correctly storing selected
            // config container per project
            auto container_id = m_selection.config_container_id();
            invoke_listeners<ISelectedConfigContainerChangedListener>(
                [container_id, project_id](auto* l)
                { l->on_selected_config_container_changed(project_id, container_id); }
            );
        }
    }
}

ObservableProjectList& ProjectInteractor::observable_project_list()
{
    return m_project_list;
}

Domain::SlicingId ProjectInteractor::selected_bed_slicing_id() const
{
    return {selected_project_id(), m_scene_interactor.bed_selection().last_selected_bed().instance_id};
}

void ProjectInteractor::on_selected_bed_instances_changed(Domain::SelectionId project_id, const Scene::BedSelection& selection)
{
    const Domain::BedRef last_selected_bed{selection.last_selected_bed()};
    const Domain::SelectionId container_id{last_selected_bed.config_container_id};

    if (container_id != m_selection.config_container_id())
        do_select_config_container(container_id);
}

void ProjectInteractor::set_dialog_provider(IMessageDialogProvider* dialog_provider)
{
    m_dialog_provider = dialog_provider;
}

void ProjectInteractor::on_slicing_input_changed(const Domain::BedRef& bed_instance)
{
    ZoneScoped;

    auto& project = selected_project();
    const Domain::BedInstance* instance{project.find_bed_instance_by_id(bed_instance.instance_id)};
    ASSERT(instance);
    const auto* config_container{project.find_config_container(bed_instance.config_container_id)};
    ASSERT(config_container);

    const auto& selected_preset = config_container->selected_preset();

    project.model().assert_is_valid();
    m_slicing_interactor.update_process(
        project.model(),
        project.metadata(),
        selected_preset.metadata(),
        config_container->build_print_config(),
        *instance
    );
}

void ProjectInteractor::on_slicing_input_removed(const Domain::BedRef& bed_instance)
{
    m_slicing_interactor.remove_bed(bed_instance.instance_id);
}

void ProjectInteractor::on_colors_changed(
    Domain::SelectionId project_id,
    Domain::SelectionId config_container_id,
    const std::vector<Domain::ColorRGB>& /*colors*/
)
{
    auto& project = selected_project();
    const auto* config_container = project.find_config_container(config_container_id);
    if (!config_container)
        return;

    const auto& selected_preset = config_container->selected_preset();
    for (const auto& bed_instance : config_container->bed_instances()) {
        m_slicing_interactor.update_process(
            project.model(),
            project.metadata(),
            selected_preset.metadata(),
            config_container->build_print_config(),
            *bed_instance
        );
    }
}

void ProjectInteractor::on_virtual_extruders_changed(
    SelectionId project_id,
    SelectionId config_container_id
)
{
    Project* project = m_workbench.find_project_by_id(project_id);
    if (project == nullptr) {
        return;
    }

    const ConfigContainer* config_container = project->find_config_container(config_container_id);
    if (config_container == nullptr) {
        return;
    }

    const SelectedPreset& selected_preset = config_container->selected_preset();
    for (const auto& bed_instance : config_container->bed_instances()) {
        m_slicing_interactor.update_process(
            project->model(),
            project->metadata(),
            selected_preset.metadata(),
            config_container->build_print_config(),
            *bed_instance
        );
    }
}

namespace {
/// ColorSlicer: objects of the printer group @p config_container_id. An object with instances in
/// several groups is left out, it prints with the colors of both.
std::vector<ModelObject*> color_group_objects(Project& project, SelectionId config_container_id)
{
    std::vector<ModelObject*> group_objects;
    for (ModelObject* object : project.model().objects) {
        if (object == nullptr)
            continue;
        const bool single_group = project.config_containers().size() == 1;
        const bool here = single_group || std::ranges::any_of(object->instances, [config_container_id](const Domain::ModelInstance* instance) {
            return instance->get_last_bed().config_container_id == config_container_id;
        });
        const bool elsewhere = !single_group && std::ranges::any_of(object->instances, [config_container_id](const Domain::ModelInstance* instance) {
            return instance->get_last_bed().config_container_id != config_container_id;
        });
        if (here && !elsewhere)
            group_objects.push_back(object);
        else if (here)
            SPDLOG_INFO("Color fit: object '{}' is in several printer groups, left alone", object->name);
    }
    return group_objects;
}
} // namespace

ProjectInteractor::ColorFit ProjectInteractor::fit_model_to_extruder_colors(
    SelectionId project_id,
    SelectionId config_container_id,
    const std::vector<std::string>& loaded_hex_colors,
    const std::vector<std::string>& old_hex_colors,
    bool apply
)
{
    namespace CI = Format::ColorImport;
    Project* project = m_workbench.find_project_by_id(project_id);
    if (project == nullptr) {
        return {};
    }
    ConfigContainer* config_container = project->find_config_container(config_container_id);
    if (config_container == nullptr || config_container->print_technology() != PrinterTechnology::FFF) {
        return {};
    }
    const ConfigItem* colour_item = config_container->project_settings().items.find("extruder_colour");
    if (colour_item == nullptr) {
        return {};
    }
    const std::vector<std::string> old_hex =
        old_hex_colors.empty() ? colour_item->get<std::vector<std::string>>() : old_hex_colors;
    const size_t slots = old_hex.size();
    if (slots == 0) {
        return {};
    }
    // Only the objects of this printer group move: the other groups have their own extruder colors.
    std::vector<ModelObject*> group_objects = color_group_objects(*project, config_container_id);
    const bool can_move = !group_objects.empty();

    // Extruders the model really prints with.
    std::vector<bool> used(slots, false);
    const auto mark = [&used](int extruder) {
        const int e = extruder <= 0 ? 1 : extruder;
        if (static_cast<size_t>(e) <= used.size())
            used[static_cast<size_t>(e) - 1] = true;
    };
    if (can_move) {
        for (ModelObject* object : group_objects) {
            const ConfigItem* object_extruder = object->object_settings.items.find("extruder");
            const int object_e = object_extruder ? object_extruder->get<int>() : 0;
            for (ModelVolume* volume : object->volumes) {
                if (volume == nullptr || !volume->is_model_part())
                    continue;
                const std::optional<ConfigItem> v = volume->volume_settings.overrides.get("extruder");
                mark(v.has_value() && v->get<int>() > 0 ? v->get<int>() : object_e);
                if (volume->is_mm_painted()) {
                    const std::vector<bool>& states = volume->mm_segmentation_facets.get_data().used_states;
                    for (size_t s = 1; s < states.size() && s <= slots; ++s)
                        if (states[s])
                            used[s - 1] = true;
                }
            }
        }
    }

    std::vector<CI::Rgba> current(slots);
    std::vector<std::optional<CI::Rgba>> loaded(slots);
    for (size_t i = 0; i < slots; ++i) {
        current[i] = CI::parse_color(old_hex[i]).value_or(CI::Rgba{});
        if (i < loaded_hex_colors.size() && !loaded_hex_colors[i].empty())
            loaded[i] = CI::parse_color(loaded_hex_colors[i]);
    }
    const CI::SlotPlan plan = CI::plan_slots(current, used, loaded);

    ColorFit fit;
    fit.old_colors      = old_hex;
    fit.used            = used;
    fit.new_extruder_of = plan.new_slot_of_old;
    for (size_t i = 0; i < slots; ++i) {
        if (!used[i])
            continue;
        const unsigned to   = plan.new_slot_of_old[i];
        const bool to_known = to >= 1 && to <= slots && loaded[to - 1].has_value();
        if (!to_known || std::ranges::find(plan.merged, i) != plan.merged.end())
            fit.unmatched.push_back(i);
    }
    for (const CI::Rgba& c : plan.slot_colors)
        fit.colors.push_back(CI::to_hex(c));
    for (size_t i = 0; i < slots; ++i)
        if (used[i] && plan.new_slot_of_old[i] != i + 1)
            fit.moves += (fit.moves.empty() ? "" : ", ") + fmt::format("{}→{}", i + 1, plan.new_slot_of_old[i]);
    for (const size_t j : plan.to_load)
        fit.to_load.push_back(fmt::format("{} {}", j + 1, CI::to_hex(plan.slot_colors[j])));
    for (const size_t i : plan.merged)
        fit.missing.push_back(fmt::format(
            // TRN ColorSlicer. 1st {} color, 2nd {} extruder number, 3rd {} its color, all as #RRGGBB.
            fmt::runtime(Biz::_u8L("{} does not fit: it would print with extruder {} ({}).")),
            CI::to_hex(current[i]),
            plan.new_slot_of_old[i],
            CI::to_hex(plan.slot_colors[plan.new_slot_of_old[i] - 1])
        ));
    {
        std::string log_used, log_map, log_colors;
        for (size_t i = 0; i < slots; ++i) {
            log_used += used[i] ? '1' : '0';
            log_map += std::to_string(plan.new_slot_of_old[i]) + " ";
            log_colors += fit.colors[i] + " ";
        }
        SPDLOG_INFO("Color fit: used {} -> extruders [{}] colors [{}]", log_used, log_map, log_colors);
    }
    if (!apply || !can_move || fit.moves.empty()) {
        return fit;
    }

    this->apply_extruder_mapping(project_id, config_container_id, plan.new_slot_of_old);
    return fit;
}

void ProjectInteractor::apply_extruder_mapping(
    SelectionId project_id,
    SelectionId config_container_id,
    const std::vector<unsigned>& new_extruder_of
)
{
    Project* project = m_workbench.find_project_by_id(project_id);
    if (project == nullptr || project->find_config_container(config_container_id) == nullptr) {
        return;
    }
    const std::vector<ModelObject*> group_objects = color_group_objects(*project, config_container_id);
    const size_t slots = new_extruder_of.size();
    const auto remap = [&new_extruder_of](int extruder) {
        return extruder >= 1 && static_cast<size_t>(extruder) <= new_extruder_of.size() ?
            static_cast<int>(new_extruder_of[static_cast<size_t>(extruder) - 1]) :
            extruder;
    };
    std::map<TriangleStateType, TriangleStateType> state_remap;
    for (size_t i = 0; i < slots; ++i) {
        const size_t from = i + 1, to = new_extruder_of[i];
        if (from != to && from < TRIANGLE_STATE_TYPE_COUNT && to < TRIANGLE_STATE_TYPE_COUNT)
            state_remap.emplace(static_cast<TriangleStateType>(from), static_cast<TriangleStateType>(to));
    }

    ElementRefs painted_volumes;
    for (ModelObject* object : group_objects) {
        // An object without an extruder prints with extruder 1: it moves too.
        ConfigItem& object_extruder = object->object_settings.items.opt("extruder");
        const int object_e = object_extruder.get<int>() <= 0 ? 1 : object_extruder.get<int>();
        if (remap(object_e) != object_e || object_extruder.get<int>() > 0)
            object_extruder.set(remap(object_e));
        for (ModelVolume* volume : object->volumes) {
            if (volume == nullptr)
                continue;
            if (const std::optional<ConfigItem> v = volume->volume_settings.overrides.get("extruder");
                v.has_value() && v->get<int>() > 0)
                volume->volume_settings.overrides.set("extruder", remap(v->get<int>()));
            if (!state_remap.empty() && volume->is_mm_painted())
                painted_volumes.emplace_back(object->id().id, 0, volume->id().id);
        }
    }
    m_scene_interactor.modify_facets_annotations(
        painted_volumes,
        Domain::FacetsAnnotationKind::MultiMaterial,
        [&state_remap](const Domain::ElementRef&, ModelVolume& volume)
        {
            Algorithms::TriangleSelector selector(volume.mesh());
            selector.deserialize(volume.mm_segmentation_facets.get_data(), false);
            selector.remap_states(state_remap);
            volume.mm_segmentation_facets.set_data(selector.serialize());
            return true;
        }
    );

    // ColorSlicer: a head that now prints a color has to be enabled (PrusaSlicer 3 beta can disable
    // extruders); the heads already enabled stay so.
    const std::vector<bool> used_now = m_extruder_interactor.used_extruders(project_id, config_container_id);
    std::vector<bool> enabled(used_now.size(), false);
    bool enable_more = false;
    for (size_t i = 0; i < used_now.size(); ++i) {
        enabled[i] = m_extruder_interactor.is_extruder_enabled(
            project_id, config_container_id, static_cast<unsigned int>(i + 1)
        );
        if (used_now[i] && !enabled[i]) {
            enabled[i]  = true;
            enable_more = true;
        }
    }
    if (enable_more) {
        m_extruder_interactor.merge_extruders(project_id, config_container_id, {}, enabled);
    }
}

tl::expected<void, std::string> ProjectInteractor::apply_virtual_extruders(
    SelectionId project_id,
    SelectionId config_container_id,
    const VirtualExtruders& new_virtual_extruders,
    const std::vector<unsigned int>& removed_virtual_extruder_ids
)
{
    Project* project = m_workbench.find_project_by_id(project_id);
    if (project == nullptr) {
        return tl::make_unexpected(std::string("Project not found."));
    }

    // Validates first, so on failure the model stays untouched.
    tl::expected<void, std::string> write_result = m_extruder_interactor.set_virtual_extruders(
        project_id,
        config_container_id,
        new_virtual_extruders
    );
    if (!write_result.has_value()) {
        return write_result;
    }

    // Facet states are numbered project wide, so ids have to be checked against every group.
    std::set<unsigned int> all_defined_ids;
    unsigned int max_physical_slot_count = 0;
    for (const std::unique_ptr<ConfigContainer>& config_container : project->config_containers()) {
        for (const VirtualExtruder& definition : config_container->virtual_extruders()) {
            all_defined_ids.insert(definition.id);
        }

        if (config_container->print_technology() == PrinterTechnology::FFF) {
            max_physical_slot_count = std::max(
                max_physical_slot_count,
                static_cast<unsigned int>(
                    config_container->selected_preset().hw_config.material_slot_count()
                )
            );
        }
    }

    // Drop references to virtual extruder ids that no ConfigGroup defines.
    bool any_reference_dropped = false;
    std::map<TriangleStateType, TriangleStateType> state_remap;
    ElementRefs volume_refs_to_remap;
    for (const unsigned int removed_id : removed_virtual_extruder_ids) {
        if (all_defined_ids.contains(removed_id) || removed_id <= max_physical_slot_count) {
            continue;
        }

        const bool id_can_be_painted = static_cast<size_t>(removed_id) < TRIANGLE_STATE_TYPE_COUNT;
        if (id_can_be_painted) {
            state_remap
                .emplace(static_cast<TriangleStateType>(removed_id), TriangleStateType::NONE);
        }

        for (ModelObject* object : project->model().objects) {
            if (object == nullptr) {
                continue;
            }

            // 0 means "inherit the defaults".
            ConfigItem& object_extruder = object->object_settings.items.opt("extruder");
            if (object_extruder.get<int>() == static_cast<int>(removed_id)) {
                object_extruder.set(0);
                any_reference_dropped = true;
            }

            for (ModelVolume* volume : object->volumes) {
                if (volume == nullptr) {
                    continue;
                }

                // Disabling the override falls back to the object value.
                const std::optional<ConfigItem> volume_extruder =
                    volume->volume_settings.overrides.get("extruder");
                if (volume_extruder.has_value()
                    && volume_extruder->get<int>() == static_cast<int>(removed_id))
                {
                    volume->volume_settings.overrides.disable("extruder");
                    any_reference_dropped = true;
                }

                if (!id_can_be_painted || !volume->is_mm_painted()) {
                    continue;
                }

                const std::vector<bool>& used_states =
                    volume->mm_segmentation_facets.get_data().used_states;
                if (static_cast<std::size_t>(removed_id) >= used_states.size()
                    || !used_states[static_cast<std::size_t>(removed_id)])
                {
                    continue;
                }

                volume_refs_to_remap.emplace_back(object->id().id, 0, volume->id().id);
                any_reference_dropped = true;
            }
        }
    }

    m_scene_interactor.modify_facets_annotations(
        volume_refs_to_remap,
        Domain::FacetsAnnotationKind::MultiMaterial,
        [&state_remap](const Domain::ElementRef&, ModelVolume& volume)
        {
            Algorithms::TriangleSelector selector(volume.mesh());
            selector.deserialize(volume.mm_segmentation_facets.get_data(), false);
            selector.remap_states(state_remap);

            volume.mm_segmentation_facets.set_data(selector.serialize());
            return true;
        }
    );

    if (!any_reference_dropped) {
        return {};
    }

    // Dropping the references changed the model, so every bed has to reslice.
    for (const std::unique_ptr<ConfigContainer>& config_container : project->config_containers()) {
        const SelectedPreset& selected_preset = config_container->selected_preset();
        for (const auto& bed_instance : config_container->bed_instances()) {
            m_slicing_interactor.update_process(
                project->model(),
                project->metadata(),
                selected_preset.metadata(),
                config_container->build_print_config(),
                *bed_instance
            );
        }
    }

    return {};
}

void ProjectInteractor::do_select_project(Domain::SelectionId project_id, InvokeLaterBag& bag)
{
    m_selection.project_id = project_id;

    invoke_listeners<ISelectedProjectChangedListener>(
        [project_id](auto* l) { l->on_selected_project_changed(project_id); }
    );

    bag.add(
        [this, project_id]
        {
            invoke_listeners<ISelectedProjectChangedListener>(
                [project_id](auto* l) { l->on_selected_project_changed_final(project_id); }
            );
        }
    );
}

void ProjectInteractor::do_select_config_container(Domain::SelectionId container_id)
{
    m_selection.set_config_container_id(container_id);
    Domain::SelectionId project_id  = m_selection.project_id;
    invoke_listeners<ISelectedConfigContainerChangedListener>(
        [container_id, project_id](auto* l)
        { l->on_selected_config_container_changed(project_id, container_id); }
    );
}

Domain::SelectionId ProjectInteractor::add_project(Domain::Project&& p)
{
    InvokeLaterBag bag;
    return add_project(std::move(p), bag);
}

Domain::SelectionId ProjectInteractor::add_project(Domain::Project&& p, InvokeLaterBag& bag)
{
    auto& projects                 = m_workbench.projects();
    Domain::SelectionId project_id = m_workbench.next_project_id();
    projects.emplace(project_id, std::move(p));
    invoke_listeners<IProjectsChangedListener>(
        [project_id](auto* l) { l->on_project_added_uninitialized(project_id); }
    );
    // select project
    do_select_project(project_id, bag);
    return project_id;
}

void ProjectInteractor::remove_project(Domain::SelectionId project_id)
{
    auto& projects = m_workbench.projects();
    auto it        = projects.find(project_id);

    ASSERT(it != projects.end());

    Platform::PlatformServices::instance().job_manager().cancel_jobs_for_project(project_id);
    m_projects_with_file_reads.erase(project_id);

    invoke_listeners<IProjectsChangedListener>(
        [project_id](auto* l) { l->on_project_will_be_removed(project_id); }
    );

    for (const std::unique_ptr<Domain::ConfigContainer>& config_container :
         it->second.config_containers())
    {
        for (const std::unique_ptr<Domain::BedInstance>& bed_instance :
             config_container->bed_instances())
        {
            m_slicing_interactor.remove_bed(bed_instance->id().id);
        }
    }

    it = projects.erase(it);

    invoke_listeners<IProjectsChangedListener>(
        [project_id](auto* l) { l->on_project_removed(project_id); }
    );

    // At least one project need to exist at all times
    if (projects.empty()) {
        new_project();
    } else {
        if (m_selection.project_id == project_id) {
            Domain::SelectionId next_selected_project_id = Domain::INVALID_ID;
            if (it != projects.end()) {
                next_selected_project_id = it->first;
            } else {
                next_selected_project_id = projects.begin()->first;
            }

            select_project(next_selected_project_id);
        }
    }
}

void ProjectInteractor::do_result_export_inner(const Domain::SlicingId id, PhysicalPrinter::PhysicalPrinterConfig&& print_host_config, PrintHost::PrintHostJobData&& job_data)
{
    // Find confing container with matching bed instance id.
    const Domain::ConfigContainer* config_container = nullptr;
    for (const auto& cc : m_workbench.project(id.project_id).config_containers()) {
        for (const auto& bi : cc->bed_instances()) {
            if (bi->id() == id.bed_instance_id) {
                config_container = cc.get();
                break;
            }
        }
        if (config_container != nullptr) {
            break;
        }
    }
    ASSERT(config_container);
    Domain::PrinterTechnology tech = config_container->selected_preset().hw_config.technology;
    if (tech == Domain::PrinterTechnology::FFF) {
        const std::optional<FDMResultRef> fdm_result{m_fdm_result_cache.get_result(id)};
        ASSERT(fdm_result);
        job_data.data_ptr = fdm_result.value().get().const_gcode();
        m_result_export_interactor.perform(std::move(print_host_config), std::move(job_data));
    } else if (tech == Domain::PrinterTechnology::SLA) {

        const std::optional<SLAResultRef> sla_result{m_sla_result_cache.get_result(id)};
        ASSERT(sla_result);
        job_data.data_ptr = sla_result.value().get().export_data;
        m_result_export_interactor.perform(std::move(print_host_config), std::move(job_data));

    } else {
        ASSERT(false);
    }
}

void ProjectInteractor::do_result_export(
    const Domain::SlicingId id,
    const boost::filesystem::path& dest_path,
    const std::string& job_name
)
{
    set_output_dir(id.project_id, dest_path);
    set_output_extension(id.project_id, dest_path.extension().string());
    m_export_destination_interactor.remember_used(
        m_removable_drive_service.is_path_on_removable_drive(dest_path) ?
            ExportDestination::ExportDestination::RemovableDrive :
            ExportDestination::ExportDestination::LocalDrive
    );
    PhysicalPrinter::PhysicalPrinterConfig config;
    config.payload = PhysicalPrinter::FileSystemExport{};
    PrintHost::PrintHostJobData data{std::monostate{}, dest_path};
    data.job_name = job_name;
    do_result_export_inner(id, std::move(config), std::move(data));
}

void ProjectInteractor::do_result_upload(
    const Domain::SlicingId id,
    const std::string& filename,
    PrintHost::PrintHostAfterUploadAction post_action,
    const PhysicalPrinter::PhysicalPrinterConfig& print_host_config
)
{
    set_output_extension(id.project_id, boost::filesystem::path(filename).extension().string());
    m_export_destination_interactor.remember_used(ExportDestination::ExportDestination::PrintHost);
    m_physical_printer_interactor.remember_used_printer(print_host_config.uuid);
    PhysicalPrinter::PhysicalPrinterConfig config {print_host_config};
    boost::filesystem::path dest_path(filename);
    PrintHost::PrintHostJobData data{std::monostate{}, dest_path};
    data.post_action = post_action;
    do_result_export_inner(id, std::move(config), std::move(data));
}

namespace {
constexpr std::chrono::seconds CONNECT_UPLOAD_TOKEN_WAIT{10};
} // namespace

void ProjectInteractor::do_result_upload_connect(
    const Domain::SlicingId id,
    const std::string& connect_msg,
    const std::string& filename_override /* = std::string()*/
)
{
    const Network::ServiceConfig& service_config = Network::ServiceConfig::instance();
    PhysicalPrinter::PhysicalPrinterConfig config;
    PhysicalPrinter::ConnectUpload auth;
    config.host = service_config.connect_api_url();
    if (config.host.empty()) {
        config.host = service_config.connect_url();
        auth.api    = PhysicalPrinter::ConnectUploadApi::Legacy;
    }
    auth.access_token = m_user_account_interactor.access_token();
    auth.on_unauthorized = [this](const std::string& access_token)
    {
        Platform::PlatformServices::instance().main_thread_dispatcher().dispatch_on_main_thread(
            [this, access_token]() { m_user_account_interactor.on_unauthorized(access_token); }
        );
    };
    config.payload = std::move(auth);

    std::string filename;
    std::string body_json;
    if (!UserAccount::ConnectUtils::config_from_json(connect_msg, config, filename, body_json)) {
        SPDLOG_ERROR("Upload to Connect has failed - failed to read Connect message.");
        report_connect_upload_error(Biz::_u8L("Prusa Connect sent an invalid print request."));
        return;
    }

    PhysicalPrinter::ConnectUpload& upload = std::get<PhysicalPrinter::ConnectUpload>(config.payload);
    if (upload.api == PhysicalPrinter::ConnectUploadApi::SlicerRest && upload.organization_id.empty()) {
        SPDLOG_ERROR(
            "Upload to Connect has failed - the Connect message has no organization for printer {}.",
            upload.printer_uuid
        );
        report_connect_upload_error(
            Biz::_u8L("Prusa Connect did not provide the organization of the selected printer.")
        );
        return;
    }
    if (upload.api == PhysicalPrinter::ConnectUploadApi::Legacy && upload.team_id.empty()) {
        SPDLOG_ERROR(
            "Upload to Connect has failed - the Connect message has no team for printer {}.",
            upload.printer_uuid
        );
        report_connect_upload_error(
            Biz::_u8L("Prusa Connect did not provide the team of the selected printer.")
        );
        return;
    }
    upload.files_url        = service_config.connect_organization_files_url(upload.organization_id);
    upload.queue_url        = service_config.connect_printer_queue_url(upload.printer_uuid);
    upload.printer_page_url = service_config.connect_printer_page_url(upload.printer_uuid);
    upload.current_access_token = [this]()
    { return m_user_account_interactor.wait_for_access_token(CONNECT_UPLOAD_TOKEN_WAIT); };
    SPDLOG_INFO(
        "Upload to Connect: printer {}, organization {}, team {}.",
        upload.printer_uuid,
        upload.organization_id,
        upload.team_id
    );

    if (!filename_override.empty()) {
        filename = filename_override;
    }

    m_export_destination_interactor.remember_used(ExportDestination::ExportDestination::Connect);
    m_physical_printer_interactor.remember_used_printer(m_physical_printer_interactor.selected_uuid());
    set_output_extension(id.project_id, boost::filesystem::path(filename).extension().string());
    PrintHost::PrintHostJobData data{std::monostate{}, filename};
    data.request_body_json = std::move(body_json);
    do_result_export_inner(id, std::move(config), std::move(data));
}

void ProjectInteractor::report_connect_upload_error(const std::string& msg)
{
    if (m_dialog_provider) {
        m_dialog_provider->show_error_dialog(msg, Biz::_u8L("Prusa Connect"));
    }
}

void ProjectInteractor::on_download_models(const std::vector<std::string>& message)
{
    if (m_raise_app_fn) {
        m_raise_app_fn();
    }
    m_file_downloader_interactor.download_files_prusaslicer_url(
        message,
        std::make_shared<FileDownloader::PrintablesFileDownloaderTag>()
    );
}
void ProjectInteractor::download_model_from_printables_tab(FileDownloader::FileDownloaderMultiTicket data)
{
    m_file_downloader_interactor.init_multi_job(std::move(data));
}

void ProjectInteractor::on_files_downloaded(
    const std::vector<boost::filesystem::path>& paths,
    FileDownloader::FileDownloaderTagPtr tag
)
{
    if (auto printables_tag =
            std::dynamic_pointer_cast<FileDownloader::PrintablesFileDownloaderTag>(tag)) {
        bool in_new_project = printables_tag->new_project;
        ASSERT(!paths.empty());
        m_file_opening_interactor.open(paths, {.new_project = in_new_project, .as_geometry = !in_new_project});
    }
}

std::string ProjectInteractor::get_project_name(Domain::SelectionId project_id) const
{
    auto it = m_workbench.projects().find(project_id);
    ASSERT(it != m_workbench.projects().end());

    return it->second.file_name();
}

std::string ProjectInteractor::get_project_save_name(Domain::SelectionId project_id) const
{
    Domain::Project* project = m_workbench.find_project_by_id(project_id);
    std::string project_name = project->file_name();
    if (project_name.empty()) {
        // if project name is empty, try to find any model_object and name the project after it
        for (Domain::ModelObject* model_object : project->model().objects) {
            if (!model_object->input_file.empty()) {
                project_name = boost::filesystem::path(model_object->input_file).stem().string();
                break;
            } else if (!model_object->name.empty()) {
                project_name = boost::filesystem::path(model_object->name).stem().string();
                break;
            }
        }
    }

    return project_name;
}

boost::filesystem::path ProjectInteractor::project_dir(Domain::SelectionId project_id, const std::string& app_config_val) const
{
    auto it = m_workbench.projects().find(project_id);
    ASSERT(it != m_workbench.projects().end());

    return it->second.directory_storage().project_dir(app_config_val);
}

void ProjectInteractor::set_project_dir(Domain::SelectionId project_id, const boost::filesystem::path& path)
{
    auto it = m_workbench.projects().find(project_id);
    ASSERT(it != m_workbench.projects().end());

    it->second.directory_storage().set_project_dir(path);
}

boost::filesystem::path ProjectInteractor::output_dir(Domain::SelectionId project_id, bool only_removable, const std::string& app_config_val) const
{
    auto it = m_workbench.projects().find(project_id);
    ASSERT(it != m_workbench.projects().end());

    if (only_removable) {
        return m_removable_drive_service.get_path_on_removable_drive(it->second.directory_storage().output_dir(app_config_val));
    }
    return it->second.directory_storage().output_dir(app_config_val);
}

void ProjectInteractor::set_output_dir(Domain::SelectionId project_id, const boost::filesystem::path& path)
{
    auto it = m_workbench.projects().find(project_id);
    ASSERT(it != m_workbench.projects().end());

    it->second.directory_storage().set_output_dir(path);
}

std::string ProjectInteractor::output_extension(Domain::SelectionId project_id, const std::string& app_config_val) const
{
    auto it = m_workbench.projects().find(project_id);
    ASSERT(it != m_workbench.projects().end());

    return it->second.directory_storage().output_extension(app_config_val);
}

void ProjectInteractor::set_output_extension(Domain::SelectionId project_id, const std::string& extension)
{
    auto it = m_workbench.projects().find(project_id);
    ASSERT(it != m_workbench.projects().end());

    it->second.directory_storage().set_output_extension(extension);
}

std::string ProjectInteractor::next_file_load_job_name(const std::string& kind)
{
    return std::string(FileOpen::FILE_LOAD_JOB_PREFIX) + "_" + kind + "_"
        + std::to_string(++m_file_load_job_counter);
}

void ProjectInteractor::report_file_load_failure(const std::string& description)
{
    SPDLOG_ERROR(description);
    invoke_listeners<IProjectsChangedListener>([&description](IProjectsChangedListener* l)
                                               { l->on_project_load_failed(description); });
}

FileOpen::FileLoadResult ProjectInteractor::handle_file_load_job_exception(std::exception_ptr eptr)
{
    std::string description = "Unknown error";
    try {
        std::rethrow_exception(eptr);
    } catch (const FileOpen::FileLoadCancelled&) {
        return FileOpen::FileLoadResult::Cancelled;
    } catch (const Loaded3MFException& e) {
        description = fmt::format("Loading file failed: {}", e.issue.msg);
    } catch (const std::exception& e) {
        description = fmt::format("Loading file failed: {}", e.what());
    } catch (...) {
    }

    report_file_load_failure(description);
    return FileOpen::FileLoadResult::Failed;
}

void ProjectInteractor::load_models_to_project(
    std::vector<boost::filesystem::path> paths,
    bool temporary_sources,
    FileOpen::FileLoadDoneFn on_done
)
{
    load_models_to_project(
        std::move(paths),
        FileLoadingLogic::ImportOptions{.temporary_sources = temporary_sources},
        [on_done = std::move(on_done)](FileOpen::FileLoadResult result, const Domain::ElementRefs&)
        {
            if (on_done) {
                on_done(result);
            }
        },
        m_dialog_provider
    );
}

std::string ProjectInteractor::load_models_to_project(
    std::vector<boost::filesystem::path> paths,
    const FileLoadingLogic::ImportOptions& import_options,
    std::function<void(FileOpen::FileLoadResult, const Domain::ElementRefs&)> on_done,
    IMessageDialogProvider* dialog_provider
)
{
    if (paths.empty()) {
        if (on_done) {
            on_done(FileOpen::FileLoadResult::Loaded, {});
        }

        return {};
    }

    // A single 3MF added to an empty project (the "Add" / "Import" button) is opened as a project, exactly like
    // "Open project": a 3MF written by another application then brings its colors and print settings and
    // starts on the printer with the most tool slots. Into a project that already has objects it is still added.
    // Files extracted from an archive (temporary_sources) are deleted right after this call, so they are
    // always imported directly: neither the project load nor the deferred OBJ import below could read them.
    if (!import_options.temporary_sources && paths.size() == 1
        && FileLoadingLogic::is_project_file(paths.front().string()) && selected_project_is_empty()) {
        return this->load_project(
            paths.front(),
            EmptyProjectAction::Replace,
            false,
            [on_done = std::move(on_done)](FileOpen::FileLoadResult result)
            {
                if (on_done) {
                    on_done(result, {});
                }
            },
            dialog_provider
        );
    }

    invoke_listeners<IProjectsChangedListener>([](IProjectsChangedListener* l) {
        l->on_file_load_started();
    });

    // A single OBJ with several colors opened in an empty project with a single extruder starts a new
    // project on the printer with the most tool slots, like a 3MF written by another application.
    if (!import_options.temporary_sources && paths.size() == 1 && selected_project_is_empty()) {
        const auto& empty_project = m_workbench.project(selected_project_id());
        const Domain::BedRef empty_bed = scene_interactor().bed_selection().last_selected_bed();
        const Domain::ConfigContainer* empty_cc = empty_project.find_config_container(empty_bed.config_container_id);
        const bool single_extruder = empty_cc == nullptr || empty_cc->selected_preset().hw_config.material_slot_count() <= 1;
        if (single_extruder) {
            if (std::optional<Domain::ImportedColors> colors = FileLoadingLogic::peek_obj_colors(paths.front())) {
                // The project is replaced from the main thread dispatcher, the same way the result of a
                // 3MF loading job is delivered, and not inside the file dialog callback: replacing it while
                // the interface is being drawn leaves the renderer with textures of the removed project.
                Platform::PlatformServices::instance().main_thread_dispatcher().dispatch_on_main_thread(
                    [this, paths, import_options, dialog_provider, colors = std::move(*colors),
                     on_done = std::move(on_done)]() mutable
                    {
                        const SelectionId previous_project_id = m_selection.project_id;
                        FileLoadingLogic::ProjectLoadData colored_project;
                        colored_project.project.imported_colors() = std::move(colors);
                        if (this->do_load_project(std::move(colored_project), {}).has_value())
                            this->remove_project(previous_project_id);
                        this->import_models_into_selected_project(
                            std::move(paths), import_options, std::move(on_done), dialog_provider
                        );
                    }
                );
                return {};
            }
        }
    }

    return this->import_models_into_selected_project(
        std::move(paths), import_options, std::move(on_done), dialog_provider
    );
}

const Domain::ConfigContainer* ProjectInteractor::selected_bed_config_container(Domain::BedRef& bed)
{
    const auto& proj = m_workbench.project(selected_project_id());
    const Domain::ConfigContainer* cc = proj.find_config_container(bed.config_container_id);
    const auto has_bed_instance = [](const Domain::ConfigContainer* container, std::size_t instance_id) {
        if (container == nullptr)
            return false;
        for (const auto& bed_instance : container->bed_instances()) {
            if (bed_instance->id().id == instance_id)
                return true;
        }
        return false;
    };
    if (!has_bed_instance(cc, bed.instance_id)) {
        // The bed selection can still point to the project that was just replaced (see above):
        // fall back to the first bed of the project that is selected now.
        cc  = proj.config_containers().front().get();
        bed = {cc->id().id, cc->bed_instances().front()->id().id};
        scene_interactor().bed_selection().select_one(bed, Scene::CameraActionOnBedSelection::CenterOnBed);
    }
    return cc;
}

std::string ProjectInteractor::import_models_into_selected_project(
    std::vector<boost::filesystem::path> paths,
    const FileLoadingLogic::ImportOptions& import_options,
    std::function<void(FileOpen::FileLoadResult, const Domain::ElementRefs&)> on_done,
    IMessageDialogProvider* dialog_provider
)
{
    const SelectionId project_id{selected_project_id()};
    Domain::BedRef selected_bed{scene_interactor().bed_selection().last_selected_bed()};
    const Domain::ConfigContainer* cc{selected_bed_config_container(selected_bed)};
    const int slot_count{static_cast<int>(cc->selected_preset().hw_config.material_slot_count())};
    // Set on the main thread when the files are added, on_done reads it right after.
    const std::shared_ptr<Domain::ElementRefs> added_instances{
        std::make_shared<Domain::ElementRefs>()
    };

    auto on_result{[this, project_id, first_path = paths.front(), import_options, added_instances](
                       std::vector<FileLoadingLogic::ImportedFileData> data
                   ) -> FileOpen::FileLoadResult
    {
        if (!project_exists(project_id)) {
            return FileOpen::FileLoadResult::Cancelled;
        }
        if (selected_project_id() != project_id) {
            select_project(project_id);
        }

        // The bed is taken now, the user could change it during the loading.
        Domain::BedRef bed{scene_interactor().bed_selection().last_selected_bed()};
        const Domain::ConfigContainer* config_container{selected_bed_config_container(bed)};
        const Domain::BedInstance& bed_instance{
            config_container->find_bed_instance(bed.instance_id)
        };
        // Colors of files written by other applications are mapped to the nearest extruder colors.
        std::vector<std::string> extruder_colors;
        if (const Domain::ConfigItem* item = config_container->project_settings().items.find("extruder_colour"))
            extruder_colors = item->get<std::vector<std::string>>();
        const std::size_t material_slots = static_cast<std::size_t>(
            std::max(static_cast<int>(config_container->selected_preset().hw_config.material_slot_count()), 1)
        );
        FileLoadingLogic::ImportOptions options_with_colors{import_options};
        options_with_colors.extruder_colors = std::move(extruder_colors);
        options_with_colors.slot_count      = material_slots;
        const FileLoadingLogic::ImportToSceneResult import_result{
            FileLoadingLogic::add_imported_files_to_scene(
                std::move(data),
                scene_interactor(),
                config_container->bed().center()
                    + Biz::Algorithms::Point::to_2d(bed_instance.transformation.get_offset()),
                options_with_colors
            )
        };
        if (import_result.instances.empty()) {
            return FileOpen::FileLoadResult::Failed;
        }

        if (!import_options.temporary_sources) {
            set_project_dir(project_id, first_path);
        }

        // ColorSlicer: as arrange_added_instances(), but an object larger than the bed (a file
        // in meters) is scaled down after asking, so it ends on the bed.
        if (selected_project_id() == project_id) {
            FitToBed::move_instances_to_bed(
                *this,
                import_result.instances,
                bed,
                m_dialog_provider,
                UndoSnapshotType::AddObject
            );
        } else {
            arrange_interactor().arrange_added_instances(
                project_id,
                import_result.instances,
                bed,
                UndoSnapshotType::AddObject
            );
        }

        if (import_result.geometry_only_3mf) {
            invoke_listeners<IProjectsChangedListener>([](IProjectsChangedListener* l) {
                l->on_geometry_only_imported();
            });
        }
        invoke_listeners<IProjectsChangedListener>(
            [project_id, &import_result](IProjectsChangedListener* l)
            { l->on_models_imported(project_id, import_result.instances); }
        );

        *added_instances = import_result.instances;
        return FileOpen::FileLoadResult::Loaded;
    }};

    return start_file_read_job(
        "models",
        std::move(paths),
        slot_count,
        project_id,
        dialog_provider,
        import_options,
        on_result,
        [on_done = std::move(on_done), added_instances](FileOpen::FileLoadResult result)
        {
            if (on_done) {
                on_done(result, *added_instances);
            }
        }
    );
}

void ProjectInteractor::load_volumes_to_selected_object(
    std::vector<boost::filesystem::path> paths,
    Domain::ModelVolumeType volume_type,
    FileOpen::FileLoadDoneFn on_done
)
{
    if (paths.empty()) {
        if (on_done) {
            on_done(FileOpen::FileLoadResult::Loaded);
        }
        return;
    }

    const SelectionId project_id{selected_project_id()};
    const Scene::ObjectSelection selection{scene_interactor().object_selection()};

    auto on_result{[this, project_id, selection, volume_type](
                       std::vector<FileLoadingLogic::ImportedFileData> data
                   ) -> FileOpen::FileLoadResult
    {
        if (selected_project_id() != project_id
            || scene_interactor().object_selection() != selection)
        {
            report_file_load_failure(
                "Loading file failed: the selection changed during the loading"
            );
            return FileOpen::FileLoadResult::Failed;
        }
        const Domain::ElementRefs volumes{
            FileLoadingLogic::add_imported_volumes_to_selected_object(
                std::move(data),
                volume_type,
                scene_interactor()
            )
        };
        invoke_listeners<IProjectsChangedListener>(
            [project_id, &volumes](IProjectsChangedListener* l)
            { l->on_volumes_imported(project_id, volumes); }
        );
        return FileOpen::FileLoadResult::Loaded;
    }};

    start_file_read_job(
        "volumes",
        std::move(paths),
        1,
        project_id,
        m_dialog_provider,
        {},
        on_result,
        on_done
    );
}

std::string ProjectInteractor::start_file_read_job(
    const std::string& kind,
    std::vector<boost::filesystem::path> paths,
    int tool_count,
    SelectionId project_id,
    IMessageDialogProvider* dialog_provider,
    const FileLoadingLogic::ImportOptions& import_options,
    std::function<FileOpen::FileLoadResult(std::vector<FileLoadingLogic::ImportedFileData>)> apply,
    FileOpen::FileLoadDoneFn on_done
)
{
    SharedStepImportSettings step_settings{make_shared_step_import_settings()};
    m_projects_with_file_reads.insert(project_id);
    const std::string job_name{next_file_load_job_name(kind)};

    Platform::PlatformServices::instance()
        .job_manager()
        .create_job(
            job_name,
            [tool_count, dialog_provider, import_options, step_settings](
                Biz::JThread::StopToken stop_token,
                Platform::IMainThreadDispatcher& dispatcher,
                Platform::JobManager::ProgressTracker progress_tracker,
                std::vector<boost::filesystem::path> paths
            )
            {
                return read_files_job(
                    stop_token,
                    dispatcher,
                    std::move(progress_tracker),
                    paths,
                    tool_count,
                    dialog_provider,
                    step_settings,
                    import_options
                );
            },
            std::move(paths)
        )
        .set_project_id(project_id)
        .on_result(
            [this, project_id, apply, on_done, step_settings](
                std::vector<FileLoadingLogic::ImportedFileData> data
            )
            {
                end_file_read(project_id);
                store_shared_step_import_settings(step_settings);
                FileOpen::FileLoadResult result{FileOpen::FileLoadResult::Failed};
                // The job ends only after this returns, a throw would keep the loading dialog open.
                try {
                    result = apply(std::move(data));
                } catch (...) {
                    result = handle_file_load_job_exception(std::current_exception());
                }
                if (on_done) {
                    on_done(result);
                }
            }
        )
        .on_exception(
            [this, project_id, on_done, step_settings](std::exception_ptr eptr)
            {
                end_file_read(project_id);
                store_shared_step_import_settings(step_settings);
                const FileOpen::FileLoadResult result{handle_file_load_job_exception(eptr)};
                if (on_done) {
                    on_done(result);
                }
            }
        )
        .start();
    return job_name;
}

void ProjectInteractor::end_file_read(SelectionId project_id)
{
    // Already erased when the project was removed.
    if (const auto it{m_projects_with_file_reads.find(project_id)};
        it != m_projects_with_file_reads.end())
    {
        m_projects_with_file_reads.erase(it);
    }
}

Domain::SelectionId ProjectInteractor::add_config_container()
{
    auto& p = m_workbench.project(m_selection.project_id);
    p.config_containers().emplace_back(std::make_unique<Domain::ConfigContainer>());
    auto& cc = *p.config_containers().back();

    m_preset_interactor.initialize_config_container_with_selected(cc);
    auto id = cc.id().id;
    initialize_bed(m_selection.project_id, id, p.bed_container());

    select_config_container(id);

    invoke_listeners<IConfigContainerListChangedListener>(
        [project_id = m_selection.project_id](auto* l)
        { l->on_config_container_list_changed(project_id); }
    );

    return id;
}

Domain::SelectionId ProjectInteractor::insert_config_container(
    Domain::SelectionId project_id,
    std::unique_ptr<Domain::ConfigContainer> config_container,
    std::size_t position
)
{
    auto& p = m_workbench.project(project_id);
    ASSERT(position <= p.config_containers().size());
    auto it{p.config_containers().insert(
        p.config_containers().begin() + position,
        std::move(config_container)
    )};

    invoke_listeners<IConfigContainerListChangedListener>(
        [project_id = m_selection.project_id](auto* l)
        { l->on_config_container_list_changed(project_id); }
    );

    auto& cc = **it;
    auto id = cc.id().id;

    m_scene_interactor.update_beds(project_id, id);

    return id;
}

Domain::SelectionId ProjectInteractor::duplicate_config_container(Domain::SelectionId config_container_id)
{
    select_config_container(config_container_id); 
    return add_config_container();
}

void ProjectInteractor::remove_config_container(Domain::SelectionId config_container_id)
{
    auto& project = m_workbench.project(m_selection.project_id);
    auto& ccs = project.config_containers();

    ASSERT(ccs.size() > 1);

    auto it = std::find_if(ccs.begin(), ccs.end(), [config_container_id](const auto& cc_ptr) { return cc_ptr->id().id == config_container_id; });
    ASSERT(it != ccs.end());

    auto to_select_it = it;
    if (++to_select_it == ccs.end()) {
        to_select_it = ccs.begin();
    }
    select_config_container((*to_select_it)->id().id);

    // Remove all beds from container before its will be erased
    Domain::ConfigContainer* cc_ptr = it->get();
    while (!cc_ptr->bed_instances().empty()) {
        const size_t bed_id = cc_ptr->bed_instances().back().get()->id().id;
        scene_interactor().remove_bed_instance(
            {.config_container_id = config_container_id, .instance_id = bed_id},
            true
        );
    }

    it = ccs.erase(it);
    scene_interactor().on_removed_config_container(project);

    invoke_listeners<IConfigContainerListChangedListener>(
        [project_id = m_selection.project_id](auto* l)
        { l->on_config_container_list_changed(project_id); }
    );
}

void ProjectInteractor::select_config_container(Domain::SelectionId container_id)
{
    if (container_id != m_selection.config_container_id())
        do_select_config_container(container_id);
}

static std::set<std::size_t> get_ids(const Domain::Project::ConfigContainerList& config_containers)
{
    std::set<std::size_t> result;
    std::ranges::transform(
        config_containers,
        std::inserter(result, result.begin()),
        [](const std::unique_ptr<Domain::ConfigContainer>& config_container)
        { return config_container->id().id; }
    );
    return result;
}

static std::set<std::size_t> get_ids(const Domain::ConfigContainer::BedInstanceList& bed_instances)
{
    std::set<std::size_t> result;
    std::ranges::transform(
        bed_instances,
        std::inserter(result, result.begin()),
        [](const std::unique_ptr<Domain::BedInstance>& bed_instance)
        { return bed_instance->id().id; }
    );
    return result;
}

static void reload_config_container_after_undo(
    Domain::SelectionId project_id,
    std::unique_ptr<Domain::ConfigContainer>& active_container,
    const std::unique_ptr<Domain::ConfigContainer>& new_container,
    Biz::Scene::SceneInteractor& scene_interactor,
    bool is_different_preset
)
{
    active_container->set_bed(new_container->bed());

    if (is_different_preset) {
        SelectedPreset& preset     = active_container->mutable_selected_preset();
        SelectedPreset& new_preset = new_container->mutable_selected_preset();
        if (preset.hw_config.id == new_preset.hw_config.id) {
            new_preset.macro_overrides = std::move(preset.macro_overrides);
        }
        preset = std::move(new_preset);
    }

    std::set<std::size_t> new_bed_instance_ids{get_ids(new_container->bed_instances())};
    std::set<std::size_t> old_bed_instance_ids{get_ids(active_container->bed_instances())};

    const Utils::SetDiff<std::size_t> bed_instances_diff{
        Utils::get_sets_diff(old_bed_instance_ids, new_bed_instance_ids)
    };

    for (std::size_t bed_instance_id : bed_instances_diff.removed) {
        scene_interactor.erase_bed_instance(
            project_id,
            Domain::BedRef{active_container->id().id, bed_instance_id}
        );
    }

    for (std::size_t bed_instance_id : bed_instances_diff.added) {
        const auto instance_it{std::ranges::find_if(
            new_container->bed_instances(),
            [&](const auto& bi) { return bi->id().id == bed_instance_id; }
        )};

        const std::size_t position{static_cast<std::size_t>(
            std::distance(new_container->bed_instances().begin(), instance_it)
        )};
        ASSERT(position < new_container->bed_instances().size());

        scene_interactor.insert_bed_instance(
            project_id,
            active_container->id().id,
            position,
            std::move(*instance_it)
        );
        // Moved out unique ptr is already guaranteed nullptr, but lets be explicit.
        *instance_it = nullptr;
    }

    for (std::size_t bed_instance_id : bed_instances_diff.changed) {
        const auto active_instance_it{std::ranges::find_if(
            active_container->bed_instances(),
            [&](const auto& bi) { return bi->id().id == bed_instance_id; }
        )};
        const auto new_instance_it{std::ranges::find_if(
            new_container->bed_instances(),
            [&](const auto& bi)
            {
                // Skip moved out of instances.
                if (!bi) {
                    return false;
                }
                return bi->id().id == bed_instance_id;
            }
        )};

        ASSERT(active_instance_it != active_container->bed_instances().end());
        ASSERT(new_instance_it != new_container->bed_instances().end());

        Domain::BedInstance& active_instance{**active_instance_it};
        const Domain::BedInstance& new_instance{**new_instance_it};

        active_instance.set_index(new_instance.index());
        active_instance.bed                  = new_instance.bed;
        active_instance.transformation       = new_instance.transformation;
        active_instance.print_volume_enabled = new_instance.print_volume_enabled;
        active_instance.wipe_tower           = new_instance.wipe_tower;
        // ColorSlicer: the snapshots have no custom_gcode, it was lost. App::Undo::Store brings back the
        // one of the step.
    }
}

void ProjectInteractor::reload_config_containers_after_undo(
    Domain::SelectionId project_id,
    Domain::Project::ConfigContainerList new_containers,
    InvokeLaterBag& listener_notifications
)
{
    Domain::Project::ConfigContainerList& old_containers{
        m_workbench.project(project_id).config_containers()
    };
    std::set<std::size_t> new_container_ids{get_ids(new_containers)};
    std::set<std::size_t> old_container_ids{get_ids(old_containers)};

    const Utils::SetDiff<std::size_t> containers_diff{
        Utils::get_sets_diff(old_container_ids, new_container_ids)
    };

    for (std::size_t id : containers_diff.removed) {
        remove_config_container(id);
    }
    for (std::size_t id : containers_diff.added) {
        auto it{std::ranges::find_if(new_containers,
            [&](const auto& cc)
            {
                ASSERT(cc);
                return cc->id().id == id;
            })
        };
        const std::size_t position{
            static_cast<std::size_t>(std::distance(new_containers.begin(), it))
        };
        ASSERT(position < new_containers.size());

        // Since the containers are in order, and modified only containers
        // are not removed, the position should be always valid, even
        // if project.config_containers.size() != new_containers.size().
        insert_config_container(project_id, std::move(*it), position);
        // Moved out unique ptr is already guaranteed nullptr, but lets be explicit.
        *it = nullptr;

        listener_notifications.add(
            [this, project_id, id]
            { m_extruder_interactor.notify_virtual_extruders_changed(project_id, id); }
        );
    }

    for (std::size_t config_container_id : containers_diff.changed) {
        auto active_it{std::ranges::find_if(
            old_containers,
            [&](const auto& cc) { return cc->id().id == config_container_id; }
        )};
        auto new_it{std::ranges::find_if(new_containers,
             [&](const auto& cc)
             {
                 // Skip moved out of containers.
                 if (!cc) {
                     return false;
                 }
                 return cc->id().id == config_container_id;
             }
        )};

        ASSERT(active_it != old_containers.end());
        ASSERT(new_it != new_containers.end());

        const SelectedPreset& active_preset = (*active_it)->selected_preset();
        const SelectedPreset& new_preset    = (*new_it)->selected_preset();
        const bool is_different_preset{
            active_preset.hw_config.id != new_preset.hw_config.id
            || active_preset.enabled_extruders != new_preset.enabled_extruders
        };

        reload_config_container_after_undo(
            project_id,
            *active_it,
            *new_it,
            m_scene_interactor,
            is_different_preset
        );

        const bool virtual_extruders_differ =
            (*active_it)->virtual_extruders() != (*new_it)->virtual_extruders();

        if (virtual_extruders_differ) {
            m_extruder_interactor.restore_virtual_extruders_after_undo(
                project_id,
                config_container_id,
                std::move((*new_it)->virtual_extruders()),
                listener_notifications
            );
        }

        if (is_different_preset) {
            invoke_listeners<ISelectedConfigContainerChangedListener>(
                [&](auto* l)
                { l->on_selected_config_container_changed(project_id, config_container_id); }
            );
        }

        m_scene_interactor.update_beds(project_id, config_container_id);
    }
}

} // namespace Slic3r::Biz
