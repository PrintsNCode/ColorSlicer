#pragma once

#include <string>
#include <vector>

#include <wx/dialog.h>

class wxBitmapComboBox;
class wxStaticBitmap;

namespace Slic3r::App::WX {

/**
 * ColorSlicer: two columns, the colors of the model on the left and, for each of them, the
 * extruder of the printer that prints it on the right, every color with a swatch and its name.
 */
class ColorMappingDialog : public wxDialog
{
public:
    struct Row
    {
        std::string label;
        std::string hex;
        int selection{0};
        bool matched{false};
    };
    struct Target
    {
        std::string label;
        std::string hex; ///< Empty for an extruder without filament.
    };
    struct Texts
    {
        std::string title;
        std::string message;
        std::string model_column;
        std::string printer_column;
        std::string not_loaded;
    };

    ColorMappingDialog(wxWindow* parent, const Texts& texts, const std::vector<Row>& rows, const std::vector<Target>& targets);

    /// Target picked for every row.
    std::vector<int> selections() const;

    /// A square of @p hex with a border; checkered when @p hex is empty (no filament).
    static wxBitmap swatch(const std::string& hex, int size);

private:
    std::vector<wxBitmapComboBox*> m_combos;
};

} // namespace Slic3r::App::WX
