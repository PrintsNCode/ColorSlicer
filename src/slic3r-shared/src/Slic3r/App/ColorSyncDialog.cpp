#include "Slic3r/App/ColorSyncDialog.hpp"

#include "Slic3r/App/ColorDropdown.hpp"
#include "Slic3r/App/ExtruderIcon.hpp"
#include "Slic3r/App/Navigator.hpp"
#include "Slic3r/App/WarningPanel.hpp"
#include "Slic3r/App/Yoga/Icon.hpp"
#include "Slic3r/App/Yoga/LayoutButton.hpp"
#include "Slic3r/App/Yoga/Text.hpp"

#include "Slic3r/Biz/Algorithms/Color.hpp"
#include "Slic3r/Biz/I18N.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"

#include <fmt/format.h>

using namespace Slic3r::App::Yoga;
using Slic3r::Biz::Algorithms::Color::encode_color;
using Slic3r::Domain::ColorRGB;

namespace Slic3r::App {

namespace {

constexpr Unit ICON_SIZE    = 16_fpx;
constexpr Unit COLUMN_WIDTH = 200_fpx;

} // namespace

ColorSyncDialog::ColorSyncDialog(
    Biz::ProjectInteractor& project_interactor,
    Biz::ColorSyncLogic::ColorSync sync,
    Done done,
    Navigator& navigator
) :
    Dialog({Biz::_u8L("Sync colors with the printer")}, "ColorSyncDialog"),
    m_project_interactor(project_interactor),
    m_navigator(navigator),
    m_sync(std::move(sync)),
    m_done(std::move(done)),
    m_reopen(navigator.current_modal_dialog()),
    m_targets(m_sync.targets)
{
    content_item()->set_modal(true);
    content_item()->set_width(520_fpx);

    content()->set_orientation(Orientation::Vertical);
    content()->set_gap(10_fpx);

    Text* intro = content()->emplace_back<Text>(Biz::_u8L(
        "Every color of the project is going to be printed with the extruder next to it. The "
        "extruders with the most similar loaded filaments are selected."
    ));
    intro->set_wrap_mode(Text::WrapMode::Wrap);

    add_separator();
    for (const Biz::ExtruderUsage& usage : m_sync.usages) {
        add_row(usage.extruder_id);
    }
    add_separator();

    Item* controls = content()->emplace_back<Item>();
    controls->set_padding(5_fpx);
    controls->set_gap(5_fpx);
    controls->set_justify_content(YGJustifyFlexEnd);

    LayoutButton* cancel_button = controls->emplace_back<LayoutButton>(Biz::_u8L("Cancel"));
    cancel_button->set_object_name("CancelColorSyncButton");
    cancel_button->callbacks().action = [this] { close_action(); };

    LayoutButton* confirm_button = controls->emplace_back<LayoutButton>(Biz::_u8L("Confirm"));
    confirm_button->set_object_name("ConfirmColorSyncButton");
    confirm_button->set_background_color(Platform::Color::AccentPrimary);
    confirm_button->set_label_font_type(Render::ImguiFontType::Bold);
    confirm_button->callbacks().action = [this]
    {
        m_navigator.set_modal_dialog(ModalDialog::None);
        m_done(m_targets);
    };
}

void ColorSyncDialog::add_row(unsigned int extruder_id)
{
    const ColorRGB& color = m_sync.project_colors.at(extruder_id - 1);

    Item* row = content()->emplace_back<Item>();
    row->set_object_name("ColorSyncRow");
    row->set_orientation(Orientation::Vertical);
    row->set_gap(8_fpx);
    row->set_padding(5_fpx);

    Item* header = row->emplace_back<Item>();
    header->set_gap(10_fpx);
    header->set_align_items(YGAlignCenter);

    Item* source = header->emplace_back<Item>();
    source->set_flex_grow(1);
    source->set_width(COLUMN_WIDTH);
    source->set_gap(6_fpx);
    source->set_align_items(YGAlignCenter);

    ExtruderIcon* icon = source->emplace_back<ExtruderIcon>();
    icon->set_width(ICON_SIZE);
    icon->set_flex_shrink(0);
    icon->set_extruder_index(extruder_id);
    icon->set_extruder_color({color.r(), color.g(), color.b()});

    Text* name = source->emplace_back<Text>(encode_color(color));
    name->set_flex_grow(1);

    Icon* arrow = header->emplace_back<Icon>(Render::Icon::ArrowRight);
    arrow->set_width(ICON_SIZE);
    arrow->set_height(ICON_SIZE);
    arrow->set_flex_shrink(0);

    ColorDropdown* target =
        header->emplace_back<ColorDropdown>(m_project_interactor, false, true, false);
    target->set_object_name("ColorSyncTarget");
    target->set_flex_grow(1);
    target->set_width(COLUMN_WIDTH);
    // The color can be loaded to an empty extruder later, so all of them can be chosen.
    target->set_extruder_enabled_fn([](int) { return true; });
    std::vector<ColorRGB> loaded_colors;
    for (const std::optional<ColorRGB>& loaded : m_sync.loaded_colors) {
        loaded_colors.push_back(loaded.value_or(ColorRGB::GRAY()));
    }
    target->set_extruder_colors(std::move(loaded_colors));

    WarningPanel* warning = row->emplace_back<WarningPanel>(Platform::Color::Warning);
    warning->set_flex_shrink(0);

    const auto select_target = [this, extruder_id, color, warning](unsigned int target_id)
    {
        m_targets[extruder_id] = target_id;

        const bool loaded = m_sync.loaded_colors.at(target_id - 1).has_value();
        warning->set_visible(!Biz::ColorSyncLogic::is_similar(m_sync, extruder_id, target_id));
        if (loaded) {
            warning->set_warning(
                Biz::_u8L("Different color"),
                Biz::_u8L("The filament loaded in the extruder has a different color.")
            );
        } else {
            warning->set_warning(
                Biz::_u8L("No filament"),
                fmt::format(
                    fmt::runtime(
                        // TRN {0} is the number of the extruder, {1} is a color, e.g. "#FF8000"
                        Biz::_u8L("Extruder {0} reports no filament. Load the color {1} there.")
                    ),
                    target_id,
                    encode_color(color)
                )
            );
        }
    };
    target->on_color_selected = [target, select_target](std::size_t index)
    { select_target(static_cast<unsigned int>(target->extruder_id_at(index))); };

    const unsigned int proposed = m_sync.targets.at(extruder_id);
    target->set_current_index(target->index_of_extruder_id(static_cast<int>(proposed)));
    select_target(proposed);
}

void ColorSyncDialog::close_action()
{
    m_navigator.set_modal_dialog(m_reopen);
}

} // namespace Slic3r::App
