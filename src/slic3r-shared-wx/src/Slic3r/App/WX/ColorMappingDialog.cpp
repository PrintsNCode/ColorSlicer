#include "Slic3r/App/WX/ColorMappingDialog.hpp"

#include <wx/bmpcbox.h>
#include <wx/button.h>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>

#include <algorithm>

namespace Slic3r::App::WX {

namespace {

wxString u8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

bool parse_hex(const std::string& hex, unsigned char& r, unsigned char& g, unsigned char& b)
{
    if (hex.size() < 7 || hex[0] != '#') {
        return false;
    }
    unsigned long value = 0;
    try {
        value = std::stoul(hex.substr(1, 6), nullptr, 16);
    } catch (...) {
        return false;
    }
    r = static_cast<unsigned char>((value >> 16) & 0xFF);
    g = static_cast<unsigned char>((value >> 8) & 0xFF);
    b = static_cast<unsigned char>(value & 0xFF);
    return true;
}

} // namespace

wxBitmap ColorMappingDialog::swatch(const std::string& hex, int size)
{
    wxImage image(size, size);
    unsigned char r = 0, g = 0, b = 0;
    const bool has_color = parse_hex(hex, r, g, b);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const bool border = x == 0 || y == 0 || x == size - 1 || y == size - 1;
            if (border) {
                image.SetRGB(x, y, 110, 110, 110);
            } else if (has_color) {
                image.SetRGB(x, y, r, g, b);
            } else {
                // No filament: light checkerboard.
                const bool dark = ((x / 4) + (y / 4)) % 2 == 0;
                const unsigned char v = dark ? 200 : 235;
                image.SetRGB(x, y, v, v, v);
            }
        }
    }
    return wxBitmap(image);
}

ColorMappingDialog::ColorMappingDialog(
    wxWindow* parent,
    const Texts& texts,
    const std::vector<Row>& rows,
    const std::vector<Target>& targets
)
    : wxDialog(parent, wxID_ANY, u8(texts.title), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
{
    const int gap  = FromDIP(8);
    const int size = FromDIP(22);

    auto* main = new wxBoxSizer(wxVERTICAL);
    auto* message = new wxStaticText(this, wxID_ANY, u8(texts.message));
    message->Wrap(FromDIP(560));
    main->Add(message, 0, wxALL | wxEXPAND, gap * 2);

    auto* scroll = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
    scroll->SetScrollRate(0, FromDIP(10));
    auto* grid = new wxFlexGridSizer(3, gap, gap * 2);
    grid->AddGrowableCol(0, 1);
    grid->AddGrowableCol(2, 1);

    wxFont bold = GetFont();
    bold.SetWeight(wxFONTWEIGHT_BOLD);
    auto* left_header = new wxStaticText(scroll, wxID_ANY, u8(texts.model_column));
    auto* right_header = new wxStaticText(scroll, wxID_ANY, u8(texts.printer_column));
    left_header->SetFont(bold);
    right_header->SetFont(bold);
    grid->Add(left_header, 0, wxALIGN_CENTER_VERTICAL);
    grid->Add(new wxStaticText(scroll, wxID_ANY, wxEmptyString));
    grid->Add(right_header, 0, wxALIGN_CENTER_VERTICAL);

    for (const Row& row : rows) {
        // Left: the color of the model.
        auto* left = new wxBoxSizer(wxHORIZONTAL);
        left->Add(new wxStaticBitmap(scroll, wxID_ANY, swatch(row.hex, size)), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
        auto* texts_column = new wxBoxSizer(wxVERTICAL);
        texts_column->Add(new wxStaticText(scroll, wxID_ANY, u8(row.label)), 0);
        if (!row.matched) {
            auto* warning = new wxStaticText(scroll, wxID_ANY, u8(texts.not_loaded));
            warning->SetForegroundColour(wxColour(230, 120, 0));
            wxFont note_font = warning->GetFont();
            note_font.SetPointSize(std::max(note_font.GetPointSize() - 1, 8));
            warning->SetFont(note_font);
            texts_column->Add(warning, 0);
        }
        left->Add(texts_column, 1, wxALIGN_CENTER_VERTICAL);
        grid->Add(left, 1, wxEXPAND | wxALIGN_CENTER_VERTICAL);

        auto* arrow = new wxStaticText(scroll, wxID_ANY, wxString::FromUTF8("\xE2\x86\x92")); // →
        arrow->SetFont(bold);
        grid->Add(arrow, 0, wxALIGN_CENTER);

        // Right: the extruder that prints it.
        auto* combo = new wxBitmapComboBox(
            scroll, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(300), -1), 0, nullptr, wxCB_READONLY
        );
        for (const Target& target : targets) {
            combo->Append(u8(target.label), swatch(target.hex, size));
        }
        if (row.selection >= 0 && row.selection < static_cast<int>(targets.size())) {
            combo->SetSelection(row.selection);
        } else if (!targets.empty()) {
            combo->SetSelection(0);
        }
        m_combos.push_back(combo);
        grid->Add(combo, 1, wxEXPAND | wxALIGN_CENTER_VERTICAL);
    }

    scroll->SetSizer(grid);
    grid->Fit(scroll);
    const int rows_height = std::min(grid->GetMinSize().GetHeight() + gap, FromDIP(460));
    scroll->SetMinSize(wxSize(grid->GetMinSize().GetWidth() + FromDIP(20), rows_height));
    main->Add(scroll, 1, wxLEFT | wxRIGHT | wxEXPAND, gap * 2);

    wxSizer* buttons = CreateStdDialogButtonSizer(wxOK | wxCANCEL);
    if (buttons != nullptr) {
        main->Add(buttons, 0, wxALL | wxEXPAND, gap * 2);
    }
    SetSizerAndFit(main);
    CenterOnParent();
}

std::vector<int> ColorMappingDialog::selections() const
{
    std::vector<int> result;
    for (const wxBitmapComboBox* combo : m_combos) {
        result.push_back(combo->GetSelection());
    }
    return result;
}

} // namespace Slic3r::App::WX
