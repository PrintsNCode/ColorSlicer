#pragma once

#include "Slic3r/Domain/BedRef.hpp"
#include "Slic3r/Domain/ElementRef.hpp"
#include "Slic3r/Domain/SelectionId.hpp"

#include <functional>
#include <vector>

namespace Slic3r::Biz {
class ArrangeInteractor;
} // namespace Slic3r::Biz

namespace Slic3r::Biz::Scene {
class SceneInteractor;
enum class SelectionMode;
} // namespace Slic3r::Biz::Scene

namespace Slic3r::Domain {
class Workbench;
} // namespace Slic3r::Domain

namespace Slic3r::Biz {

class ClipboardInteractor
{
public:
    ClipboardInteractor() = delete;
    ClipboardInteractor(
        Scene::SceneInteractor& scene_interactor,
        ArrangeInteractor& arrange_interactor,
        const Domain::Workbench& workbench
    );
    ~ClipboardInteractor() = default;

    /**
     * @brief Returns true if the current selection is non-empty and can be copied.
     */
    bool can_copy() const;

    /**
     * @brief Returns true if the clipboard has valid content that can be pasted.
     */
    bool can_paste() const;

    /**
     * @brief Stores the current selection for later pasting.
     * @param project_id ID of the project containing the selected objects.
     */
    void copy(Domain::SelectionId project_id);

    /**
     * @brief Pastes stored selection into the currently selected project.
     * @param project_id ID of the target project to paste into.
     */
    void paste(Domain::SelectionId project_id);

    /**
     * @brief ColorSlicer: pastes objects into the selected project in another way, see
     * ModelColors::paste_objects(). It returns false when they have to be pasted as they are.
     */
    using PasteObjectsFn =
        std::function<bool(Domain::SelectionId source_project_id, const Domain::ElementRefs& instances)>;
    void set_paste_objects_fn(PasteObjectsFn fn);

private:
    struct Clipboard
    {
        Domain::SelectionId source_project_id{Domain::INVALID_ID};
        Scene::SelectionMode mode{};
        Domain::ElementRefs selected_elements;

        bool is_empty() const;
        void clear();
    };

    void paste_objects(Domain::SelectionId project_id);
    void paste_volumes(Domain::SelectionId project_id);

    Scene::SceneInteractor& m_scene_interactor;
    ArrangeInteractor& m_arrange_interactor;
    const Domain::Workbench& m_workbench;

    Clipboard m_clipboard;
    PasteObjectsFn m_paste_objects_fn;
};

} // namespace Slic3r::Biz
