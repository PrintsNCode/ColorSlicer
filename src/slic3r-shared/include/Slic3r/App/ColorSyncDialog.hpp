#pragma once

#include "Slic3r/App/ModalDialog.hpp"
#include "Slic3r/App/Yoga/Dialog.hpp"
#include "Slic3r/Biz/ColorSyncLogic.hpp"

#include <functional>

namespace Slic3r::Biz {
class ProjectInteractor;
} // namespace Slic3r::Biz

namespace Slic3r::App {

class Navigator;

/**
 * @brief Lets the user check and change which extruder of the printer prints each color of the
 * project before they are synced.
 */
class ColorSyncDialog : public Yoga::Dialog
{
public:
    using Done = std::function<void(const Biz::ExtruderTargets&)>;

    ColorSyncDialog(
        Biz::ProjectInteractor& project_interactor,
        Biz::ColorSyncLogic::ColorSync sync,
        Done done,
        Navigator& navigator
    );

protected:
    void close_action() override;

private:
    void add_row(unsigned int extruder_id);

    Biz::ProjectInteractor& m_project_interactor;
    Navigator& m_navigator;
    Biz::ColorSyncLogic::ColorSync m_sync;
    Done m_done;
    ModalDialog m_reopen;
    Biz::ExtruderTargets m_targets;
};

} // namespace Slic3r::App
