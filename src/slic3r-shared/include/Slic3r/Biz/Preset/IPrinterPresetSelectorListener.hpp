#pragma once

#include <string>

namespace Slic3r::Biz::Preset {

class IPrinterPresetSelectorListener
{
public:
    virtual ~IPrinterPresetSelectorListener() = default;

    virtual void on_printer_preset_selection_warning(const std::string& msg) = 0;
    /// ColorSlicer: a message which needs nothing from the user (colors synced), shown briefly.
    virtual void on_printer_preset_selection_info(const std::string& msg) { (void) msg; }
};

} // namespace Slic3r::Biz::Preset
