#pragma once

#include "Slic3r/Domain/Preset/Types.hpp"
#include "Slic3r/Domain/Preset/EvaluatedPreset.hpp"

#include <wx/dialog.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

class wxStaticText;
class wxButton;
class wxChoice;
class wxCheckBox;

namespace Slic3r::Biz::Preset {
class PresetInteractor;
struct PresetItem;
} // namespace Slic3r::Biz::Preset

namespace Slic3r::App::WX {
class DiffViewCtrl;

namespace Diff {
enum class Location : int;
struct Row;
} // namespace Diff

class DiffDialog : public wxDialog
{
public:
    using PresetKind = Domain::Preset::PresetKind;

    // diff per preset kind
    DiffDialog(
        const Slic3r::Biz::Preset::PresetInteractor& preset_interactor,
        std::optional<PresetKind> kind = std::nullopt
    );

    ~DiffDialog() = default;

private:
    void init_from_selection();

    const Biz::Preset::PresetItem& printer_item(int selected_printer);

    void select_printer(
        int selection,
        Diff::Location location,
        int print_selection      = 0,
        int tool_print_selection = 0,
        int material_selection   = 0
    );
    void select_print(
        int selection,
        Diff::Location location,
        int tool_print_selection = 0,
        int material_selection   = 0
    );

    // imptement for vector
    void select_tool_print(
        size_t tool_id,
        size_t tool_print_id,
        Diff::Location location,
        int material_selection = 0
    );
    void select_material(int selection, Diff::Location location);

    void create_tree();
    void compare();
    /// ColorSlicer: puts the ticked values of @p location into the presets in use.
    void copy_to_current(Diff::Location location, bool only_ticked);

    void update_tree();

    bool show_printers() const;
    bool show_prints() const;
    bool show_tool_prints() const;
    bool show_materials() const;

private:
    const Slic3r::Biz::Preset::PresetInteractor& m_preset_interactor;

    wxStaticText* m_top_info_line{nullptr};
    wxStaticText* m_bottom_info_line{nullptr};

    Diff::Row* m_printers{nullptr};
    Diff::Row* m_prints{nullptr};
    Diff::Row* m_tools_prints{nullptr};
    Diff::Row* m_tool_materials{nullptr};

    DiffViewCtrl* m_tree{nullptr};

    bool m_can_compare{true};
    std::optional<PresetKind> m_kind;

    using DiffsPerKind = std::map<PresetKind, std::vector<std::string>>;
    DiffsPerKind m_diffs_per_kind;

    // ColorSlicer: config boxes compared per kind (left, right) and their tools, for copying.
    std::map<PresetKind, std::pair<const Domain::ConfigBox*, const Domain::ConfigBox*>> m_boxes_per_kind;
    size_t m_tool_left{0};
    size_t m_tool_right{0};
    wxButton* m_copy_left_button{nullptr};
    wxButton* m_copy_right_button{nullptr};
    wxChoice* m_copy_from{nullptr};
};

/**
 * ColorSlicer: the print settings of the 3MF file the project was opened from, next to the print
 * preset in use. Ticked values of the file can be put into the preset (experimental), and the
 * values of the preset brought back.
 */
class FileSettingsDialog : public wxDialog
{
public:
    FileSettingsDialog(
        Biz::Preset::PresetInteractor& preset_interactor,
        const std::vector<std::pair<std::string, std::string>>& file_settings
    );

private:
    void update_tree();
    void use_file_values();
    void restore_preset_values();

    Biz::Preset::PresetInteractor& m_preset_interactor;
    std::vector<std::pair<std::string, std::string>> m_file_settings;
    /// The print config box in use with the values of the file.
    std::unique_ptr<Domain::ConfigBox> m_file_box;
    DiffViewCtrl* m_tree{nullptr};
    wxStaticText* m_info_line{nullptr};
    wxCheckBox* m_only_differences{nullptr};
};

} // namespace Slic3r::App::WX
