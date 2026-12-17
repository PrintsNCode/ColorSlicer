#include "Slic3r/App/Material/MaterialApplyToSameType.hpp"

#include "Slic3r/App/AppServices.hpp"
#include "Slic3r/App/IDialogManager.hpp"
#include "Slic3r/App/PopNotification/PopNotificationCenter.hpp"

#include "Slic3r/Biz/I18N.hpp"
#include "Slic3r/Biz/OverridableConfigBoxInteractor.hpp"
#include "Slic3r/Biz/OverridableConfigBoxObservableList.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Biz/Preset/PresetInteractor.hpp"
#include "Slic3r/Biz/Preset/PresetSelectionCheck.hpp"

#include <fmt/format.h>

#include <map>

using namespace std::chrono_literals;

namespace Slic3r::App {

namespace {

bool has_unsaved_changes(const Biz::Preset::PresetInteractor& preset_interactor, size_t slot_index)
{
    const auto& cbi_list = preset_interactor.material_cbi_list();
    if (slot_index >= cbi_list.size()) {
        return false;
    }
    const auto list = cbi_list.at(slot_index).config_box_overridable_list().lock();
    return list && list->is_dirty();
}

std::string selected_preset_name(
    const Biz::Preset::PresetInteractor& preset_interactor,
    size_t slot_index
)
{
    const auto& presets = preset_interactor.material_presets();
    if (slot_index >= presets.size()) {
        return {};
    }
    const auto& list = presets.at(slot_index);
    return list.selected_index() < list.items().size() ?
        list.items().at(list.selected_index()).ui_preset_name() :
        std::string{};
}

} // namespace

std::string apply_material_to_same_type_label(
    const Biz::ProjectInteractor& project_interactor,
    size_t slot_index
)
{
    const auto& preset_interactor = project_interactor.preset_interactor();
    const std::string type        = preset_interactor.selected_material_type(slot_index);
    if (type.empty() || preset_interactor.same_type_material_slots(slot_index).empty()) {
        return {};
    }
    // TRN ColorSlicer button: puts this filament preset on the other extruders with the same
    // filament type. {} is the type, for example PLA.
    return fmt::format(fmt::runtime(Biz::_u8L("Apply to all {}")), type);
}

void apply_material_to_same_type(Biz::ProjectInteractor& project_interactor, size_t slot_index)
{
    Biz::Preset::PresetInteractor& preset_interactor = project_interactor.preset_interactor();
    const std::string type = preset_interactor.selected_material_type(slot_index);
    auto& dialog_manager   = AppServices::instance().dialog_manager();

    if (has_unsaved_changes(preset_interactor, slot_index)) {
        dialog_manager.show_info_dialog(
            fmt::format(
                fmt::runtime(
                    // TRN ColorSlicer. {} is a filament type, for example PLA.
                    Biz::_u8L("This filament has unsaved changes. Save them as a preset first, "
                              "then apply it to all {} extruders.")
                ),
                type
            ),
            fmt::format(fmt::runtime(Biz::_u8L("Apply to all {}")), type)
        );
        return;
    }

    const std::vector<size_t> slots = preset_interactor.same_type_material_slots(slot_index);
    if (type.empty() || slots.empty()) {
        return;
    }
    const std::string id =
        preset_interactor.selected_printer_preset().materials.at(slot_index).id;
    std::map<size_t, std::string> ids;
    for (size_t slot : slots) {
        ids.emplace(slot, id);
    }
    if (!Biz::Preset::PresetSelectionCheck::can_select_material_presets(preset_interactor, ids)) {
        return;
    }
    std::string extruders;
    for (size_t slot : slots) {
        preset_interactor.select_material_preset(slot, id, true, "");
        extruders += (extruders.empty() ? "" : ", ") + std::to_string(slot + 1);
    }

    AppServices::instance().pop_notification_center().upsert_notification(
        {PopNotification::PopNotificationType::Custom,
         PopNotification::PopNotificationLevel::Regular,
         10s,
         PopNotification::PopNotificationLayoutHeaderText(
             fmt::format(fmt::runtime(Biz::_u8L("Apply to all {}")), type),
             fmt::format(
                 // TRN ColorSlicer notification. The first {} is a filament preset, the second
                 // one a list of extruders like "2, 3, 5".
                 fmt::runtime(Biz::_u8L("\"{}\" is now used by extruders {}.")),
                 selected_preset_name(preset_interactor, slot_index),
                 extruders
             )
         ),
         {},
         project_interactor.selected_project_id()},
        [](const PopNotification::PopNotificationPayload&,
           const PopNotification::PopNotificationPayload&) { return false; }
    );
}

} // namespace Slic3r::App
