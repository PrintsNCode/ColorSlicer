#include "Slic3r/Biz/PhysicalPrinter/PhysicalPrinterInteractor.hpp"

#include "Slic3r/Biz/Preset/PresetInteractor.hpp"
#include "Slic3r/Biz/Preset/PresetSelectionCheck.hpp"
#include "Slic3r/Biz/ProjectScoped.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Biz/ProjectSettingsInteractor.hpp"
#include "Slic3r/Biz/UserAccount/UserAccountInteractor.hpp"
#include "Slic3r/Biz/Platform/PlatformServices.hpp"
#include "Slic3r/Biz/Platform/IAppConfigProvider.hpp"
#include "Slic3r/Biz/PrintHost/IPrintHost.hpp"
#include "Slic3r/Biz/PrintHost/PrintHostFactory.hpp"
#include "Slic3r/Biz/PrintHost/PrintHostJobData.hpp"
#include "Slic3r/Biz/Platform/JobManager/JobManager.hpp"
#include "Slic3r/Biz/I18N.hpp"
#include "Slic3r/Biz/IMessageDialogProvider.hpp"
#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"
#include "Slic3r/Biz/ExtruderInteractor.hpp"
#include "Slic3r/Biz/IUndoProvider.hpp"
#include "Slic3r/Biz/ModelColors.hpp"
#include <fmt/format.h>
#include "Slic3r/Domain/Preset/HwConfig.hpp"
#include "Slic3r/Domain/Workbench.hpp"

#include "Slic3r/Log.hpp"
#include "nlohmann/json.hpp"

#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <algorithm>
#include <memory>
#include <optional>
#include <variant>

namespace Slic3r::Biz::PhysicalPrinter {

namespace {

constexpr const char* CONNECTION_TEST_JOB_NAME = "physical_printer_connection_test";
constexpr size_t CONNECT_PRINTERS_OFFSET       = 0;

bool auth_type_supported_by_host(Domain::PrintHostType type, Domain::PrintHostAuthType auth_type)
{
    if (type != Domain::PrusaLink && type != Domain::SL1Host) {
        return true;
    }
    return auth_type != Domain::PrintHostAuthType::None;
}

PhysicalPrinterConfig connect_printer_config(const ConnectPrinter::ConnectPrinter& printer)
{
    ConnectUpload upload;
    upload.printer_uuid = printer.uuid;
    upload.state        = printer.state;
    return {
        std::move(upload),
        {},
        printer.name.empty() ? printer.model : printer.name,
        printer.uuid,
        hw_config_from_connect_json(printer.json)
    };
}

} // namespace

PhysicalPrinterInteractor::PhysicalPrinterInteractor(
    Domain::Workbench& workbench,
    ProjectInteractor& project_interactor,
    Platform::IMainThreadDispatcher& dispatcher,
    Preset::PresetInteractor& preset_interactor,
    UserAccount::UserAccountInteractor& user_account_interactor
) :
    m_workbench(workbench),
    m_project_contexts(std::make_unique<ProjectContexts>(project_interactor)),
    m_dispatcher(dispatcher),
    m_preset_interactor(preset_interactor),
    m_user_account_interactor(user_account_interactor),
    m_connect_printer_service(dispatcher, user_account_interactor),
    m_listener_scope_preset_interactor(m_preset_interactor, *this),
    m_listener_scope_connect_printer(m_connect_printer_service, *this),
    m_printer_preset_selector(preset_interactor),
    m_project_interactor(project_interactor)
{
    read_storage();
    restore_last_used_selection();
}

PhysicalPrinterInteractor::~PhysicalPrinterInteractor()
{
    ASSERT(
        m_dispatcher.is_closed(),
        "There must be no queued events (not even in the future),"
        " because they may remember the address of this instance!"
    );
}

void PhysicalPrinterInteractor::read_storage()
{
    std::vector<PhysicalPrinterConfig> printers;
    printers.reserve(m_storage.all_printers().size());

    for (const auto& [uuid, printer] : m_storage.all_printers()) {
        if (!is_connect_printer(printer)) {
            printers.push_back(printer);
        }
    }

    m_observable_list.reset(std::move(printers));
}

void PhysicalPrinterInteractor::restore_last_used_selection()
{
    auto& services = Platform::PlatformServices::instance();
    if (!services.has_app_config_provider()) {
        return;
    }
    m_last_used_uuid = services.app_config_provider().last_used_physical_printer();

    auto index = find_index(m_last_used_uuid);
    if (!index || !can_be_selected_at(*index)) {
        return;
    }
    m_selected_uuid      = m_last_used_uuid;
    m_explicit_selection = true;
}

void PhysicalPrinterInteractor::set_last_used(const std::string& uuid)
{
    if (uuid == m_last_used_uuid) {
        return;
    }
    m_last_used_uuid = uuid;
    auto& services   = Platform::PlatformServices::instance();
    if (services.has_app_config_provider()) {
        services.app_config_provider().set_last_used_physical_printer(uuid);
    }
}

void PhysicalPrinterInteractor::remember_used_printer(const std::string& uuid)
{
    if (!find_index(uuid)) {
        return;
    }
    set_last_used(uuid);
}

bool PhysicalPrinterInteractor::can_be_selected_at(size_t index) const
{
    const auto& printer = m_observable_list.at(index);
    if (is_connect_printer(printer)) {
        return m_user_account_interactor.is_logged_in();
    }
    return true;
}

bool PhysicalPrinterInteractor::apply_selection(
    const PhysicalPrinterConfig& physical_printer,
    bool apply_hw_config,
    const Preset::PreferredMaterialTypes& material_types
)
{
    // ColorSlicer: the colors the model was made for. Selecting the printer config below can already
    // replace them (new presets), so the model is fitted against these and not the ones left after it.
    const std::vector<std::string> colors_before =
        apply_hw_config ? current_extruder_colors() : std::vector<std::string>{};

    // Hw config can be missing for Connect printers with incomplete data
    if (apply_hw_config && physical_printer.hw_config.has_value()) {
        if (physical_printer.is_runtime) {
            // the printer config is applied only when the user picks the printer
            m_preset_interactor.select_printer_config(
                physical_printer.hw_config->id,
                material_types,
                true
            );
        } else if (auto result = m_preset_interactor.select_external_printer_config(
                       physical_printer.hw_config.value(),
                       material_types,
                       true
                   );
                   !result.has_value())
        {
            SPDLOG_WARN(
                "Cannot select printer config of physical printer '{}': {}",
                physical_printer.name,
                result.error()
            );
            // TRN Warning shown when a picked printer has no matching printer profile.
            m_printer_preset_selector.warn(_u8L("No local printer profile matches the selected printer."));
            return false;
        }

        m_printer_preset_selector.warn_material_mismatches(material_types);
    }

    m_selected_uuid = physical_printer.uuid;
    if (Domain::ConfigContainer* config_container = current_config_container()) {
        config_container->physical_printer_selection() = {
            physical_printer.uuid,
            physical_printer.name
        };
    }

    // ColorSlicer: picking a printer keeps the colors of the project; the filaments of the printer
    // replace them only with "Sync colors from printer". New presets may have reset them.
    if (apply_hw_config && !colors_before.empty()) {
        const std::vector<std::string> colors_now = current_extruder_colors();
        if (colors_now.size() == colors_before.size() && colors_now != colors_before) {
            m_project_interactor.project_settings_interactor().set_colors_from_connect(
                m_current_project_id, m_current_container_id, colors_before
            );
        }
    }

    this->invoke_listeners<IPhysicalPrinterChangedListener>(
        [](auto* listener) { listener->on_selected_physical_printer_changed(); }
    );
    return true;
}

Preset::PreferredMaterialTypes
PhysicalPrinterInteractor::connect_material_types(const PhysicalPrinterConfig& printer) const
{
    const auto* upload = std::get_if<ConnectUpload>(&printer.payload);
    if (upload == nullptr || !printer.hw_config.has_value()) {
        return {};
    }
    const ConnectPrinter::ConnectPrinter* connect_printer =
        m_connect_printer_service.find(upload->printer_uuid);
    if (connect_printer == nullptr) {
        return {};
    }
    try {
        return Preset::PrinterPresetSelector::connect_material_types(
            nlohmann::json::parse(connect_printer->json),
            printer.hw_config->material_slot_count()
        );
    } catch (const nlohmann::json::exception& e) {
        SPDLOG_ERROR("Failed to parse Connect printer json: {}", e.what());
    }
    return {};
}

std::vector<std::string>
PhysicalPrinterInteractor::connect_material_colors(const PhysicalPrinterConfig& printer) const
{
    const auto* upload = std::get_if<ConnectUpload>(&printer.payload);
    if (upload == nullptr || !printer.hw_config.has_value()) {
        return {};
    }
    const ConnectPrinter::ConnectPrinter* connect_printer =
        m_connect_printer_service.find(upload->printer_uuid);
    if (connect_printer == nullptr) {
        return {};
    }
    try {
        return Preset::PrinterPresetSelector::connect_material_colors(
            nlohmann::json::parse(connect_printer->json),
            printer.hw_config->material_slot_count()
        );
    } catch (const nlohmann::json::exception& e) {
        SPDLOG_ERROR("Failed to parse Connect printer json: {}", e.what());
    }
    return {};
}

void PhysicalPrinterInteractor::log_connect_tools(const PhysicalPrinterConfig& printer) const
{
    // What Connect reports for every tool, so a missing color can be told from a missing material.
    const auto* upload = std::get_if<ConnectUpload>(&printer.payload);
    const ConnectPrinter::ConnectPrinter* connect_printer =
        upload ? m_connect_printer_service.find(upload->printer_uuid) : nullptr;
    if (connect_printer == nullptr) {
        return;
    }
    try {
        const nlohmann::json json = nlohmann::json::parse(connect_printer->json);
        if (json.contains("tools") && json["tools"].is_object()) {
            for (const auto& [key, tool] : json["tools"].items()) {
                const nlohmann::json mpi = tool.is_object() && tool.contains("material_package_instance") ?
                    tool["material_package_instance"] :
                    nlohmann::json();
                SPDLOG_INFO("Connect color sync: tool {} material_package_instance = {}", key, mpi.dump());
            }
        }
    } catch (const nlohmann::json::exception& e) {
        SPDLOG_ERROR("Connect color sync: bad printer json: {}", e.what());
    }
}

std::vector<std::string> PhysicalPrinterInteractor::current_extruder_colors()
{
    const Domain::ConfigContainer* cc = current_config_container();
    if (cc == nullptr || cc->print_technology() != Domain::PrinterTechnology::FFF) {
        return {};
    }
    const Domain::ConfigItem* item = cc->project_settings().items.find("extruder_colour");
    return item ? item->get<std::vector<std::string>>() : std::vector<std::string>{};
}

namespace {

/// ColorSlicer: a name for @p hex the user can recognize, "Red #C12E1F".
std::string color_label(const std::string& hex)
{
    namespace CI = Format::ColorImport;
    const std::optional<CI::Rgba> color = CI::parse_color(hex);
    if (!color.has_value()) {
        return hex;
    }
    struct Named
    {
        CI::Rgba color;
        std::string name;
    };
    const std::vector<Named> names{
        // TRN ColorSlicer: color names shown next to a filament color.
        {{255, 255, 255, 255}, _u8L("White")},
        {{0, 0, 0, 255}, _u8L("Black")},
        {{128, 128, 128, 255}, _u8L("Gray")},
        {{192, 192, 192, 255}, _u8L("Silver")},
        {{220, 20, 30, 255}, _u8L("Red")},
        {{128, 0, 20, 255}, _u8L("Dark red")},
        {{184, 115, 51, 255}, _u8L("Copper")},
        {{255, 140, 0, 255}, _u8L("Orange")},
        {{255, 215, 0, 255}, _u8L("Yellow")},
        {{212, 175, 55, 255}, _u8L("Gold")},
        {{40, 170, 60, 255}, _u8L("Green")},
        {{20, 90, 40, 255}, _u8L("Dark green")},
        {{107, 142, 35, 255}, _u8L("Olive green")},
        {{0, 90, 220, 255}, _u8L("Blue")},
        {{0, 30, 100, 255}, _u8L("Navy blue")},
        {{110, 190, 240, 255}, _u8L("Light blue")},
        {{0, 180, 180, 255}, _u8L("Turquoise")},
        {{130, 50, 170, 255}, _u8L("Purple")},
        {{255, 130, 190, 255}, _u8L("Pink")},
        {{230, 0, 120, 255}, _u8L("Magenta")},
        {{110, 65, 30, 255}, _u8L("Brown")},
        {{210, 160, 110, 255}, _u8L("Light brown")},
        {{230, 215, 180, 255}, _u8L("Beige")},
    };
    std::vector<CI::Rgba> candidates;
    for (const Named& named : names) {
        candidates.push_back(named.color);
    }
    return names[CI::nearest_index(*color, candidates)].name + " " + CI::to_hex(*color);
}

} // namespace

std::optional<std::string> PhysicalPrinterInteractor::find_connect_printer_for_colors()
{
    if (const PhysicalPrinterConfig* printer = selected_physical_printer_data();
        printer != nullptr && is_connect_printer(*printer)) {
        return printer->uuid;
    }
    const Domain::ConfigContainer* config_container = current_config_container();
    if (config_container == nullptr) {
        return std::nullopt;
    }
    const Domain::Preset::HwPrinterConfig& hw_config = config_container->selected_preset().hw_config;
    std::optional<size_t> found;
    for (size_t i = 0; i < m_observable_list.size(); ++i) {
        if (!is_connect_printer_index(i) || !can_be_selected_at(i) || !is_printer_compatible(i, hw_config)) {
            continue;
        }
        const auto* upload = std::get_if<ConnectUpload>(&m_observable_list.at(i).payload);
        const bool online  = upload != nullptr
            && upload->state != ConnectPrinter::ConnectPrinterState::Offline
            && upload->state != ConnectPrinter::ConnectPrinterState::Unknown;
        if (!found.has_value() || online) {
            found = i;
        }
        if (online) {
            break;
        }
    }
    if (!found.has_value()) {
        return std::nullopt;
    }
    return m_observable_list.at(*found).uuid;
}

bool PhysicalPrinterInteractor::sync_colors_with_printer()
{
    const std::optional<std::string> uuid = find_connect_printer_for_colors();
    if (!uuid.has_value()) {
        m_printer_preset_selector.warn(
            // TRN ColorSlicer warning of the "Sync colors from printer" button.
            _u8L("No Prusa Connect printer of this model is available. Log in to Prusa Connect and check that the printer is online.")
        );
        return false;
    }
    if (*uuid != m_selected_uuid && !select_uuid(*uuid)) {
        return false;
    }
    const PhysicalPrinterConfig* printer = selected_physical_printer_data();
    if (printer == nullptr) {
        return false;
    }
    log_connect_tools(*printer);

    const std::vector<std::string> loaded = connect_material_colors(*printer);
    const Preset::PreferredMaterialTypes loaded_types = connect_material_types(*printer);
    const size_t reported = static_cast<size_t>(
        std::ranges::count_if(loaded, [](const std::string& c) { return !c.empty(); })
    );
    if (reported == 0) {
        m_printer_preset_selector.warn(
            // TRN ColorSlicer warning when the Connect printer sent no filament colors.
            _u8L("The printer did not report any filament color. The colors of the project are kept.")
        );
        return false;
    }

    const Domain::SelectionId project_id   = m_current_project_id;
    const Domain::SelectionId container_id = m_current_container_id;

    // Heads whose nozzles can not print together (0.4 and 0.8) are never enabled at once: only the
    // most that can are proposed, the user may still pick another one.
    std::vector<bool> has_filament;
    for (const std::string& color : loaded) {
        has_filament.push_back(!color.empty());
    }
    const std::vector<bool> combined =
        ModelColors::most_combined_extruders(m_preset_interactor, has_filament);
    std::vector<std::string> proposed_colors = loaded;
    for (size_t j = 0; j < loaded.size(); ++j) {
        if (!combined[j]) {
            proposed_colors[j].clear();
        }
    }

    ProjectInteractor::ColorFit fit =
        m_project_interactor
            .fit_model_to_extruder_colors(project_id, container_id, proposed_colors, {}, false);
    const size_t slots = fit.colors.size();
    if (slots == 0 || fit.new_extruder_of.size() != slots) {
        return false;
    }

    // Every extruder with a filament gets its color; the others keep theirs until a color is sent there.
    std::vector<std::string> colors(slots);
    for (size_t j = 0; j < slots; ++j) {
        colors[j] = j < loaded.size() && !loaded[j].empty() ? loaded[j] :
            (j < fit.old_colors.size() ? fit.old_colors[j] : fit.colors[j]);
    }
    std::vector<unsigned> new_extruder_of = fit.new_extruder_of;
    std::vector<bool> to_load(slots, false);
    // Every color of the model with the extruder that will print it: the user checks and changes
    // them at once. A color without a matching filament starts on the closest loaded one.
    namespace CI = Format::ColorImport;
    std::vector<CI::Rgba> loaded_rgba;
    std::vector<size_t> loaded_index;
    for (size_t j = 0; j < slots; ++j) {
        if (j < proposed_colors.size() && !proposed_colors[j].empty()) {
            if (const std::optional<CI::Rgba> c = CI::parse_color(proposed_colors[j])) {
                loaded_rgba.push_back(*c);
                loaded_index.push_back(j);
            }
        }
    }
    std::vector<size_t> row_extruder;
    std::vector<IMessageDialogProvider::ColorMappingRow> rows;
    for (size_t i = 0; i < slots; ++i) {
        if (!fit.used[i]) {
            continue;
        }
        const bool matched = std::ranges::find(fit.unmatched, i) == fit.unmatched.end();
        int selection      = static_cast<int>(new_extruder_of[i]) - 1;
        if (!matched && !loaded_rgba.empty()) {
            if (const std::optional<CI::Rgba> c = CI::parse_color(fit.old_colors[i])) {
                selection = static_cast<int>(loaded_index[CI::nearest_index(*c, loaded_rgba)]);
            }
        }
        rows.push_back({
            // TRN ColorSlicer: a color of the model. 1st {} extruder number, 2nd {} color like "Silver #D1D3D5".
            fmt::format(fmt::runtime(_u8L("Extruder {} of the project: {}")), i + 1, color_label(fit.old_colors[i])),
            fit.old_colors[i],
            selection,
            matched
        });
        row_extruder.push_back(i);
    }
    std::vector<IMessageDialogProvider::ColorMappingTarget> targets;
    for (size_t j = 0; j < slots; ++j) {
        if (j < loaded.size() && !loaded[j].empty()) {
            // TRN ColorSlicer choice. 1st {} extruder number, 2nd {} color like "Red #FF0000".
            targets.push_back({fmt::format(fmt::runtime(_u8L("Extruder {}: {} (loaded)")), j + 1, color_label(loaded[j])), loaded[j]});
        } else {
            // TRN ColorSlicer choice. {} is the extruder number.
            targets.push_back({fmt::format(fmt::runtime(_u8L("Extruder {}: empty, load the color there")), j + 1), std::string{}});
        }
    }

    if (!rows.empty()) {
        std::optional<std::vector<int>> picked;
        bool answered = false;
        IMessageDialogProvider* dialogs = m_project_interactor.dialog_provider();
        const std::string title = _u8L("Sync colors with the printer");
        const std::string text  = _u8L(
            "Every color of the model prints with the extruder on its right. Change the ones you want; "
            "the colors marked in orange are not loaded in the printer."
        );
        if (dialogs != nullptr) {
            dialogs->show_color_mapping_dialog(
                title,
                text,
                rows,
                targets,
                [&picked, &answered](std::optional<std::vector<int>> answer)
                {
                    picked   = std::move(answer);
                    answered = true;
                }
            );
        } else {
            std::vector<int> proposed;
            for (const auto& row : rows) {
                proposed.push_back(row.selection);
            }
            picked   = proposed;
            answered = true;
        }
        if (!answered || !picked.has_value() || picked->size() != rows.size()) {
            // Cancelled: nothing changes.
            return false;
        }
        for (size_t r = 0; r < rows.size(); ++r) {
            const int target = (*picked)[r];
            if (target < 0 || static_cast<size_t>(target) >= slots) {
                continue;
            }
            const size_t i     = row_extruder[r];
            const size_t j     = static_cast<size_t>(target);
            new_extruder_of[i] = static_cast<unsigned>(j + 1);
            if ((j >= loaded.size() || loaded[j].empty()) && !to_load[j]) {
                // An empty extruder takes the color sent there first.
                colors[j]  = fit.old_colors[i];
                to_load[j] = true;
            }
        }
    }
    {
        std::string log;
        for (size_t i = 0; i < slots; ++i) {
            if (fit.used[i]) {
                log += fmt::format("{}:{}->{} ", i + 1, fit.old_colors[i], new_extruder_of[i]);
            }
        }
        SPDLOG_INFO("Connect color sync: model colors {}", log);
    }

    // Every head with a filament gets the material preset of its type, also the heads the model
    // does not use (picking the printer does it only when the printer was not selected yet).
    m_preset_interactor.select_materials_by_type(loaded_types);

    // Ctrl+Z brings back these colors, the painting and the enabled extruders.
    m_project_interactor.undo_provider().before_colors_change();

    // An unused extruder without filament that is the target of nothing keeps its color; an extruder
    // that received a moved color shows it.
    m_project_interactor.apply_extruder_mapping(project_id, container_id, new_extruder_of);

    // The extruders with a filament are switched on, the empty ones nothing prints with are off,
    // so the printer group matches the printer even with an empty project. The ones that print go first.
    std::vector<bool> printing = ModelColors::printing_extruders(
        m_project_interactor.project(project_id),
        *ASSERT_VAL(current_config_container())
    );
    printing.resize(slots);
    for (size_t j = 0; j < slots; ++j) {
        printing[j] = printing[j] || to_load[j];
    }
    const std::vector<bool> enabled = ModelColors::enable_extruders(
        m_project_interactor,
        {printing,
         combined,
         m_project_interactor.extruder_interactor().used_extruders(project_id, container_id),
         has_filament}
    );

    // Last: selecting materials and extruders must not put other colors over the printer ones.
    m_project_interactor.project_settings_interactor().set_colors_from_connect(project_id, container_id, colors);
    {
        std::string log;
        for (size_t j = 0; j < slots; ++j) {
            log += fmt::format("{}:{}{} ", j + 1, colors[j], j < loaded.size() && !loaded[j].empty() ? "" : "(no filament)");
        }
        SPDLOG_INFO("Connect color sync: extruder colors {}", log);
    }

    std::string moves;
    for (size_t i = 0; i < slots; ++i) {
        if (fit.used[i] && new_extruder_of[i] != i + 1) {
            moves += (moves.empty() ? "" : ", ") + fmt::format("{}→{}", i + 1, new_extruder_of[i]);
        }
    }
    std::string text = moves.empty() ?
        // TRN ColorSlicer notification after "Sync colors from printer".
        _u8L("Colors synced with the printer.") :
        // TRN ColorSlicer notification. {} is a list like "1→6, 7→1".
        fmt::format(fmt::runtime(_u8L("Colors synced with the printer: {}.")), moves);
    std::string load_list;
    for (size_t j = 0; j < slots; ++j) {
        if (to_load[j]) {
            load_list += (load_list.empty() ? "" : ", ") + fmt::format("{} {}", j + 1, color_label(colors[j]));
        }
    }
    if (!load_list.empty()) {
        // TRN ColorSlicer notification. {} is a list like "5 White #FFFFFF" (extruder and color).
        text += "\n" + fmt::format(fmt::runtime(_u8L("Load these filaments: {}.")), load_list);
    }
    std::string disabled_list;
    for (size_t j = 0; j < slots; ++j) {
        if (printing[j] && !enabled[j]) {
            disabled_list += (disabled_list.empty() ? "" : ", ") + std::to_string(j + 1);
        }
    }
    if (!disabled_list.empty()) {
        // TRN ColorSlicer notification. {} is a list of extruder numbers, like "2, 4".
        text += "\n" + fmt::format(fmt::runtime(_u8L("Extruders left off (no print profile fits their nozzles with the others): {}.")), disabled_list);
    }
    m_project_interactor.undo_provider().take_snapshot(UndoSnapshotType::EditExtruders);
    // Nothing to do for the user unless filaments have to be loaded: a short message then.
    if (load_list.empty() && disabled_list.empty()) {
        m_printer_preset_selector.inform(text);
    } else {
        m_printer_preset_selector.warn(text);
    }
    SPDLOG_INFO("Connect color sync: {}", text);
    return true;
}

void PhysicalPrinterInteractor::clear_selection()
{
    if (m_selected_uuid.empty()) {
        return;
    }
    m_selected_uuid.clear();
    this->invoke_listeners<IPhysicalPrinterChangedListener>(
        [](auto* listener) { listener->on_selected_physical_printer_changed(); }
    );
}

bool PhysicalPrinterInteractor::can_apply_hw_config(
    const PhysicalPrinterConfig& printer,
    const Preset::PreferredMaterialTypes& material_types
)
{
    // the same branches as in apply_selection()
    if (!printer.hw_config.has_value()) {
        return true;
    }
    if (printer.is_runtime) {
        return Preset::PresetSelectionCheck::can_select_printer_config(
            m_preset_interactor,
            printer.hw_config->id,
            material_types
        );
    }
    return Preset::PresetSelectionCheck::can_select_external_printer_config(
        m_preset_interactor,
        printer.hw_config.value(),
        material_types
    );
}

bool PhysicalPrinterInteractor::select_uuid(const std::string& uuid)
{
    const PhysicalPrinterConfig printer                 = printer_config_at(index_of(uuid));
    const Preset::PreferredMaterialTypes material_types = connect_material_types(printer);
    return can_apply_hw_config(printer, material_types) && pick_printer(printer, material_types);
}

bool PhysicalPrinterInteractor::pick_printer(
    const PhysicalPrinterConfig& printer,
    const Preset::PreferredMaterialTypes& material_types
)
{
    if (!apply_selection(printer, true, material_types)) {
        return false;
    }
    m_explicit_selection = true;

    this->invoke_listeners<IPhysicalPrinterChangedListener>(
        [](auto* listener) { listener->on_physical_printer_picked(); }
    );
    return true;
}

void PhysicalPrinterInteractor::select_default()
{
    m_explicit_selection = false;

    const Domain::ConfigContainer* config_container = current_config_container();
    if (config_container == nullptr) {
        if (!find_index(m_selected_uuid)) {
            clear_selection();
        }
        return;
    }

    const Domain::Preset::HwPrinterConfig& hw_config =
        config_container->selected_preset().hw_config;
    const std::string uuid = config_container->physical_printer_selection().uuid;
    if (std::optional<size_t> index = find_index(uuid);
        index && can_be_selected_at(*index) && is_printer_compatible(*index, hw_config, true))
    {
        apply_selection(printer_config_at(*index), false);
    } else if (std::optional<size_t> index = find_compatible_index(m_current_project_id, hw_config))
    {
        apply_selection(printer_config_at(*index), false);
    } else {
        clear_selection();
    }
}

void PhysicalPrinterInteractor::remove_uuid(const std::string& uuid)
{
    size_t index = index_of(uuid);
    ASSERT(!is_connect_printer_index(index));
    ASSERT(!m_observable_list.at(index).is_runtime);
    bool was_selected = (uuid == m_selected_uuid);

    m_storage.remove_one(uuid);
    m_observable_list.remove({index, index});

    if (was_selected) {
        select_default();
    }

    if (uuid == m_last_used_uuid) {
        set_last_used({});
    }
}

bool PhysicalPrinterInteractor::is_printer_upload_selected() const
{
    const PhysicalPrinterConfig* printer = selected_physical_printer_data();
    return printer != nullptr && std::holds_alternative<PrinterUpload>(printer->payload);
}

bool PhysicalPrinterInteractor::is_connect_printer_selected() const
{
    const PhysicalPrinterConfig* printer = selected_physical_printer_data();
    return printer != nullptr && is_connect_printer(*printer);
}

bool PhysicalPrinterInteractor::create_or_save_physical_printer(
    const PhysicalPrinterConfig& printer
)
{
    const Preset::PreferredMaterialTypes material_types = printer.uuid == m_selected_uuid ?
        Preset::PreferredMaterialTypes{} :
        connect_material_types(printer);
    // checked before the printer is stored, so the stored printer and the selected
    // printer config are kept in sync on cancel
    if ((is_connect_printer(printer) && !find_index(printer.uuid))
        || !can_apply_hw_config(printer, material_types))
    {
        return false;
    }
    pick_printer(m_storage.all_printers().at(save_physical_printer(printer)), material_types);
    return true;
}

PhysicalPrinterConfig
PhysicalPrinterInteractor::with_selected_nozzles(const PhysicalPrinterConfig& printer)
{
    PhysicalPrinterConfig result                    = printer;
    const Domain::ConfigContainer* config_container = current_config_container();
    if (is_connect_printer(printer)
        && printer.uuid == m_selected_uuid
        && printer.hw_config.has_value()
        && config_container != nullptr)
    {
        const auto& tools = config_container->selected_preset().hw_config.tools;
        if (tools.size() == printer.hw_config->tools.size()) {
            result.hw_config->tools = tools;
        }
    }
    return result;
}

std::string PhysicalPrinterInteractor::save_physical_printer(const PhysicalPrinterConfig& printer)
{
    const PhysicalPrinterConfig& processed_printer = m_storage.save_or_create(printer);

    std::optional<size_t> index = find_index(processed_printer.uuid);
    if (index.has_value()) {
        m_observable_list.set(printer_config_at(index.value()), index.value());
    } else {
        m_observable_list.append(processed_printer);
    }
    return processed_printer.uuid;
}

ObservableList<PhysicalPrinterConfig>& PhysicalPrinterInteractor::observable_list()
{
    return m_observable_list;
}

const ObservableList<PhysicalPrinterConfig>& PhysicalPrinterInteractor::observable_list() const
{
    return m_observable_list;
}

ConnectPrinter::ConnectPrinterService& PhysicalPrinterInteractor::connect_printer_service()
{
    return m_connect_printer_service;
}

Preset::PrinterPresetSelector& PhysicalPrinterInteractor::printer_preset_selector()
{
    return m_printer_preset_selector;
}

bool PhysicalPrinterInteractor::is_connect_printer_index(size_t index) const
{
    return index >= CONNECT_PRINTERS_OFFSET
        && index < CONNECT_PRINTERS_OFFSET + m_connect_printer_count;
}

PhysicalPrinterConfig PhysicalPrinterInteractor::printer_config_at(size_t index) const
{
    // Connect printers are not in the storage, they are owned by the Connect printer service
    if (is_connect_printer_index(index)) {
        return create_connect_printer_config(
            m_connect_printer_service.at(index - CONNECT_PRINTERS_OFFSET)
        );
    }
    const PhysicalPrinterConfig& printer = m_observable_list.at(index);
    return printer.is_runtime ? printer : m_storage.all_printers().at(printer.uuid);
}

Domain::ConfigContainer* PhysicalPrinterInteractor::current_config_container()
{
    Domain::Project* project = m_workbench.find_project_by_id(m_current_project_id);
    return project ? project->find_config_container(m_current_container_id) : nullptr;
}

void PhysicalPrinterInteractor::sync_runtime_printers(Domain::SelectionId project_id)
{
    const size_t offset = CONNECT_PRINTERS_OFFSET + m_connect_printer_count;
    if (m_runtime_printer_count > 0) {
        m_observable_list.remove({offset, offset + m_runtime_printer_count - 1});
    }
    const std::vector<PhysicalPrinterConfig>& runtime_printers =
        m_project_contexts->project(project_id).runtime_printers;
    for (size_t i = 0; i < runtime_printers.size(); ++i) {
        m_observable_list.insert(runtime_printers[i], offset + i);
    }
    m_runtime_printer_count       = runtime_printers.size();
    m_runtime_printers_project_id = project_id;
}

std::optional<size_t> PhysicalPrinterInteractor::find_compatible_index(
    Domain::SelectionId project_id,
    const Domain::Preset::HwPrinterConfig& hw_config
) const
{
    auto is_compatible = [&](size_t index)
    {
        // Runtime printers in the list may belong to another project
        return (!m_observable_list.at(index).is_runtime
                || m_runtime_printers_project_id == project_id)
            && can_be_selected_at(index)
            && is_printer_compatible(index, hw_config);
    };
    if (std::optional<size_t> index = find_index(m_selected_uuid); index && is_compatible(*index)) {
        return index;
    }
    for (size_t i = 0; i < m_observable_list.size(); ++i) {
        if (is_compatible(i)) {
            return i;
        }
    }
    return std::nullopt;
}

const PhysicalPrinterConfig& PhysicalPrinterInteractor::get_or_create_runtime_printer(
    Domain::SelectionId project_id,
    const Domain::PhysicalPrinterSelection& selection,
    const Domain::Preset::HwPrinterConfig& hw_config
)
{
    const std::string& name = selection.name.empty() ? hw_config.name : selection.name;

    std::vector<PhysicalPrinterConfig>& runtime_printers =
        m_project_contexts->project(project_id).runtime_printers;
    auto it = std::ranges::find_if(
        runtime_printers,
        [&](const PhysicalPrinterConfig& printer)
        { return printer.name == name && printer.hw_config->id == hw_config.id; }
    );
    if (it != runtime_printers.end()) {
        return *it;
    }

    // Uuid from 3mf is not reused, it may belong to a printer which is not available yet
    PhysicalPrinterConfig printer;
    printer.payload    = FileSystemExport{false};
    printer.name       = name;
    printer.uuid       = boost::uuids::to_string(boost::uuids::random_generator()());
    printer.hw_config  = hw_config;
    printer.is_runtime = true;
    return runtime_printers.emplace_back(std::move(printer));
}

void PhysicalPrinterInteractor::load_physical_printers_from_3mf(Domain::SelectionId project_id)
{
    Domain::Project* project = m_workbench.find_project_by_id(project_id);
    ASSERT(project != nullptr);

    for (const std::unique_ptr<Domain::ConfigContainer>& config_container :
         project->config_containers())
    {
        Domain::PhysicalPrinterSelection& selection =
            config_container->physical_printer_selection();
        const Domain::Preset::HwPrinterConfig& hw_config =
            config_container->selected_preset().hw_config;

        if (std::optional<size_t> index = find_index(selection.uuid); index
            && !m_observable_list.at(*index).is_runtime
            && is_printer_compatible(*index, hw_config, true))
        {
            continue;
        }

        if (selection.uuid.empty()) {
            if (std::optional<size_t> index = find_compatible_index(project_id, hw_config)) {
                const PhysicalPrinterConfig& printer = m_observable_list.at(*index);
                selection = {printer.uuid, printer.name};
                continue;
            }
        }

        const PhysicalPrinterConfig& printer =
            get_or_create_runtime_printer(project_id, selection, hw_config);
        selection = {printer.uuid, printer.name};
    }

    m_runtime_printers_project_id.reset();
}

void PhysicalPrinterInteractor::sync_selection()
{
    if (!find_index(m_selected_uuid)) {
        select_default();
    }
}

PhysicalPrinterConfig PhysicalPrinterInteractor::create_connect_printer_config(
    const ConnectPrinter::ConnectPrinter& printer
) const
{
    PhysicalPrinterConfig config = connect_printer_config(printer);
    if (!config.hw_config.has_value()) {
        return config;
    }
    if (const auto it = m_storage.all_printers().find(printer.uuid);
        it != m_storage.all_printers().end()
        && it->second.hw_config->model == config.hw_config->model)
    {
        config.hw_config->sheet.id = it->second.hw_config->sheet.id;
    }

    // External hw config from Connect has no names and visual data, take them from the bundle.
    auto full_hw_config = m_preset_interactor.evaluate_external_printer_config(*config.hw_config);
    if (!full_hw_config.has_value()) {
        SPDLOG_WARN(
            "Cannot evaluate hw config of Connect printer '{}': {}",
            printer.name,
            full_hw_config.error()
        );
        return config;
    }
    Domain::Preset::HwPrinterConfig& hw_config = *config.hw_config;
    hw_config.printer_id = full_hw_config->printer_id;
    hw_config.repo_id    = full_hw_config->repo_id;
    hw_config.vendor_id  = full_hw_config->vendor_id;
    hw_config.features                         = full_hw_config->features;
    hw_config.visual     = full_hw_config->visual;
    hw_config.sheet      = full_hw_config->sheet;
    hw_config.tool_count = full_hw_config->tool_count;
    for (size_t i = 0; i < std::min(hw_config.tools.size(), full_hw_config->tools.size()); ++i) {
        hw_config.tools[i].id   = full_hw_config->tools[i].id;
        hw_config.tools[i].name = full_hw_config->tools[i].name;
    }
    for (const auto& [addr, feeder] : full_hw_config->feeders) {
        hw_config.feeders[addr].id = feeder.id;
        hw_config.feeders[addr].slot_count = feeder.slot_count;
    }

    std::get<ConnectUpload>(config.payload).loaded_materials =
        loaded_materials_from_connect_json(printer.json, hw_config.material_slot_count());

    auto vendor_it = m_workbench.preset_bundle().vendor_bundles.find(full_hw_config->vendor_id);
    if (vendor_it != m_workbench.preset_bundle().vendor_bundles.end()) {
        hw_config.name       = suggest_name(hw_config, vendor_it->second.vendor_data, false);
        hw_config.short_name = suggest_name(hw_config, vendor_it->second.vendor_data, true);
    } else {
        hw_config.name       = full_hw_config->name;
        hw_config.short_name = full_hw_config->short_name;
    }

    return config;
}

void
PhysicalPrinterInteractor::on_inserted(const ConnectPrinter::ConnectPrinter& printer, size_t index)
{
    auto cfg = create_connect_printer_config(printer);

    m_observable_list.insert(cfg, CONNECT_PRINTERS_OFFSET + index);
    ++m_connect_printer_count;
    sync_selection();

    const Domain::ConfigContainer* config_container = current_config_container();
    if (!m_explicit_selection
        && printer.uuid == m_last_used_uuid
        && m_selected_uuid != printer.uuid
        && config_container != nullptr
        && is_printer_compatible(
            CONNECT_PRINTERS_OFFSET + index,
            config_container->selected_preset().hw_config
        ))
    {
        apply_selection(cfg, false);
    }
}

void PhysicalPrinterInteractor::on_removed(const IndexRange& index_range)
{
    m_observable_list.remove(
        {CONNECT_PRINTERS_OFFSET + index_range.from, CONNECT_PRINTERS_OFFSET + index_range.to}
    );
    m_connect_printer_count -= index_range.to - index_range.from + 1;
    sync_selection();
}

void PhysicalPrinterInteractor::on_updated(const IndexRange& index_range)
{
    for (size_t i = index_range.from; i <= index_range.to; ++i) {
        PhysicalPrinterConfig config =
            create_connect_printer_config(m_connect_printer_service.at(i));
        const PhysicalPrinterConfig& current = m_observable_list.at(CONNECT_PRINTERS_OFFSET + i);
        const ConnectUpload& upload          = std::get<ConnectUpload>(config.payload);
        const ConnectUpload& current_upload  = std::get<ConnectUpload>(current.payload);
        if (config.name != current.name
            || upload.state != current_upload.state
            || upload.loaded_materials != current_upload.loaded_materials
            || config.hw_config.has_value() != current.hw_config.has_value()
            || (config.hw_config.has_value()
                && (config.hw_config->printer_id != current.hw_config->printer_id
                    || config.hw_config->tools != current.hw_config->tools)))
        {
            const bool is_selected = config.uuid == m_selected_uuid;
            m_observable_list.set(std::move(config), CONNECT_PRINTERS_OFFSET + i);
            if (is_selected) {
                this->invoke_listeners<IPhysicalPrinterChangedListener>(
                    [](auto* listener) { listener->on_selected_physical_printer_updated(); }
                );
            }
        }
    }
}

void PhysicalPrinterInteractor::on_reset()
{
    if (m_connect_printer_count > 0) {
        on_removed({0, m_connect_printer_count - 1});
    }
    for (size_t i = 0; i < m_connect_printer_service.size(); ++i) {
        on_inserted(m_connect_printer_service.at(i), i);
    }
}

size_t PhysicalPrinterInteractor::index_of(const std::string& uuid) const
{
    return *ASSERT_VAL(find_index(uuid));
}

std::optional<size_t> PhysicalPrinterInteractor::find_index(const std::string& uuid) const
{
    for (size_t i = 0; i < m_observable_list.size(); ++i) {
        if (m_observable_list.at(i).uuid == uuid) {
            return i;
        }
    }
    return std::nullopt;
}

const PhysicalPrinterConfig* PhysicalPrinterInteractor::selected_physical_printer_data() const
{
    std::optional<size_t> index = find_index(m_selected_uuid);
    return index ? &m_observable_list.at(*index) : nullptr;
}

bool PhysicalPrinterInteractor::is_printer_compatible(
    size_t index,
    const Domain::Preset::HwPrinterConfig& config,
    bool remembered
) const
{
    const PhysicalPrinterConfig& printer = m_observable_list.at(index);
    // Connect printer with incomplete data has no hw config to compare
    if (is_connect_printer(printer) && !printer.hw_config.has_value()) {
        return true;
    }
    return is_physical_printer_compatible(
        printer,
        config,
        !(remembered && is_connect_printer(printer))
    );
}

void PhysicalPrinterInteractor::on_selected_config_container_changed(
    Domain::SelectionId project_id,
    Domain::SelectionId container_id
)
{
    m_current_project_id   = project_id;
    m_current_container_id = container_id;
    if (m_runtime_printers_project_id != project_id) {
        sync_runtime_printers(project_id);
    }
    select_default();
}

void PhysicalPrinterInteractor::on_preset_bundles_initialized()
{
    migrate_hw_configs();
}

void PhysicalPrinterInteractor::on_preset_bundles_reloaded()
{
    migrate_hw_configs();
}

void PhysicalPrinterInteractor::migrate_hw_configs()
{
    // Update storage hw_configs
    {
        std::vector<PhysicalPrinterConfig> updated_printers;

        for (const auto& printer : m_storage.all_printers() | std::views::values) {
            if (printer.hw_config.has_value()) {
                auto hw_config = printer.hw_config.value();
                if (auto result = m_preset_interactor.migrate_hw_config(hw_config);
                    result.has_value() && result.value())
                {
                    auto p = printer; // intentional copy
                    p.hw_config = hw_config;
                    updated_printers.emplace_back(std::move(p));
                }
            }
        }
        for (const auto& printer : updated_printers) {
            m_storage.save_or_create(printer);
        }
    }

    // update observable_list
    for (size_t i = 0; i < m_observable_list.size(); ++i) {
        auto& printer = m_observable_list.at(i);
        if (printer.hw_config.has_value()) {
            auto hw_config = printer.hw_config.value();
            if (auto result = m_preset_interactor.migrate_hw_config(hw_config);
                result.has_value() && result.value())
            {
                auto p = printer; // intentional copy
                p.hw_config = hw_config;
                m_observable_list.set(p, i);
            };
        }
    }
}

bool PhysicalPrinterInteractor::is_connection_testable(const PhysicalPrinterConfig& printer) const
{
    if (printer.host.empty()) {
        return false;
    }

    const PrinterUpload* upload = std::get_if<PrinterUpload>(&printer.payload);
    if (upload == nullptr) {
        return false;
    }

    return auth_type_supported_by_host(upload->type, upload->auth_type);
}

bool PhysicalPrinterInteractor::is_connection_test_in_flight() const
{
    return m_connection_test_in_flight;
}

void PhysicalPrinterInteractor::test_printer_connection(
    const PhysicalPrinterConfig& printer,
    std::function<void(PrintHostTestResult)> callback
)
{
    if (m_connection_test_in_flight || !is_connection_testable(printer)) {
        return;
    }

    m_connection_test_callback  = std::move(callback);
    m_connection_test_in_flight = true;

    const size_t generation    = ++m_connection_test_generation;
    m_connection_test_job_name = CONNECTION_TEST_JOB_NAME + std::to_string(generation);

    PhysicalPrinterConfig config = printer;

    std::function job_func = [](JThread::StopToken stop_token,
                                PhysicalPrinterConfig printer) -> PrintHostTestResult
    {
        std::unique_ptr<PrintHost::IPrintHost> host = PrintHost::create_print_host(
            std::move(printer),
            PrintHost::PrintHostJobData{std::monostate{}, {}}
        );
        if (!host) {
            // TRN Error shown when no print host implementation matches the printer settings.
            return {false, {}, _u8L("Could not get a valid printer host reference.")};
        }

        std::string msg;
        const bool ok = host->test(
            msg,
            [stop_token](Network::IHttp::Progress, bool& cancel)
            {
                if (stop_token.stop_requested()) {
                    cancel = true;
                }
            },
            [stop_token](Network::IHttp::Retry, bool& cancel)
            {
                if (stop_token.stop_requested()) {
                    cancel = true;
                }
            }
        );

        if (stop_token.stop_requested()) {
            return {false, {}, {}};
        }

        return {ok, std::string{host->get_name()}, ok ? std::string{} : std::move(msg)};
    };

    Platform::PlatformServices::instance()
        .job_manager()
        .create_job(m_connection_test_job_name, std::move(job_func), std::move(config))
        .on_result([this, generation](PrintHostTestResult result)
                   { finish_connection_test(generation, std::move(result)); })
        .on_exception(
            [this, generation](const std::exception_ptr&)
            {
                // TRN Error shown when the print host connection test itself failed unexpectedly.
                finish_connection_test(generation, {false, {}, _u8L("Connection test failed.")});
            }
        )
        .start();
}

void PhysicalPrinterInteractor::cancel_edited_printer_connection_test()
{
    if (!m_connection_test_in_flight) {
        return;
    }

    ++m_connection_test_generation;
    m_connection_test_in_flight = false;
    m_connection_test_callback  = nullptr;

    if (Platform::PlatformServices::instance().has_job_manager()) {
        Platform::PlatformServices::instance().job_manager().request_job_stop(
            m_connection_test_job_name
        );
    }
    m_connection_test_job_name.clear();
}

void
PhysicalPrinterInteractor::finish_connection_test(size_t generation, PrintHostTestResult result)
{
    if (generation != m_connection_test_generation) {
        return;
    }

    m_connection_test_in_flight = false;
    m_connection_test_job_name.clear();

    std::function<void(PrintHostTestResult)> callback = std::move(m_connection_test_callback);
    m_connection_test_callback                        = nullptr;

    if (callback) {
        callback(std::move(result));
    }
}

} // namespace Slic3r::Biz::PhysicalPrinter
