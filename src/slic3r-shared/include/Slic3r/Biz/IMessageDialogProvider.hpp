#pragma once

#include <string>
#include <functional>
#include <optional>
#include <vector>

namespace Slic3r::Biz {

struct StepLoadDialogResult {
    bool    do_not_show_again = false;
    double  linear_precision  = 0.1;
    double  angle_precision   = 5.0;
    bool    apply_to_all      = false;
};

class IMessageDialogProvider
{
public:
    using YesNoCallback           = std::function<void(bool answer)>;
    using CheckBoxCheckedCallback = std::function<void(bool checked)>;
    using Button                  = std::pair<std::string, std::function<void()>>;

    IMessageDialogProvider()          = default;
    virtual ~IMessageDialogProvider() = default;

    virtual void show_yesno_dialog(
        const std::string& title,
        const std::string& text,
        const YesNoCallback& callback
    ) = 0;
    virtual void show_rich_yesno_dialog(
        const std::string& title,
        const std::string& text,
        const std::string& check_text,
        const YesNoCallback& callback,
        const CheckBoxCheckedCallback& checked_callback
    ) = 0;
    virtual void show_yesnocancel_dialog(
        const std::string& title,
        const std::string& text,
        const Button& yes,
        const Button& no,
        const Button& cancel
    ) = 0;
    virtual void
    show_info_dialog(const std::string& text, const std::string& title = std::string(), bool is_marked = false) = 0;
    virtual void
    show_warning_dialog(const std::string& text, const std::string& title = std::string()) = 0;
    virtual void
    show_error_dialog(const std::string& text, const std::string& title = std::string()) = 0;

    
    /**
     * @brief ColorSlicer: lets the user pick one of @p choices.
     * @param callback Gets the index picked, or nullopt when the dialog was cancelled. Providers
     * without a user interface answer @p selection.
     */
    virtual void show_choice_dialog(
        const std::string& title,
        const std::string& text,
        const std::vector<std::string>& choices,
        int selection,
        const std::function<void(std::optional<int>)>& callback
    )
    {
        (void) title;
        (void) text;
        (void) choices;
        if (callback) {
            callback(selection);
        }
    }

    /// ColorSlicer: one color of the model in show_color_mapping_dialog().
    struct ColorMappingRow
    {
        std::string label;   ///< "Extruder 1 of the project: Silver #D1D3D5"
        std::string hex;     ///< "#RRGGBB"
        int selection{0};    ///< Proposed target
        bool matched{false}; ///< A loaded filament matches it
    };
    /// ColorSlicer: one extruder of the printer in show_color_mapping_dialog().
    struct ColorMappingTarget
    {
        std::string label; ///< "Extruder 3: Black #000000 (loaded)"
        std::string hex;   ///< Filament color, empty for an extruder without filament
    };

    /**
     * @brief ColorSlicer: shows every color of the model next to the extruder that will print it
     * and lets the user change them.
     * @param callback Gets the chosen target of every row, or nullopt when cancelled. Providers
     * without a user interface answer the proposed targets.
     */
    virtual void show_color_mapping_dialog(
        const std::string& title,
        const std::string& text,
        const std::vector<ColorMappingRow>& rows,
        const std::vector<ColorMappingTarget>& targets,
        const std::function<void(std::optional<std::vector<int>>)>& callback
    )
    {
        (void) title;
        (void) text;
        (void) targets;
        if (callback) {
            std::vector<int> selections;
            for (const ColorMappingRow& row : rows) {
                selections.push_back(row.selection);
            }
            callback(selections);
        }
    }

    virtual std::optional<StepLoadDialogResult> show_load_step_dialog(
        const std::string& filename,
        double linear_precision,
        double angle_precision,
        bool multiple
    ) = 0;
};

} // namespace Slic3r::Biz
