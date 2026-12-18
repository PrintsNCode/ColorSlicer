#pragma once

#include "Slic3r/Domain/BedRef.hpp"
#include "Slic3r/Domain/BoundingBox.hpp"
#include "Slic3r/Domain/ElementRef.hpp"
#include "Slic3r/Biz/IUndoProvider.hpp"
#include "Slic3r/Domain/SelectionId.hpp"
#include "Slic3r/Domain/Transformation.hpp"

#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Domain {
class ModelInstance;
class Project;
} // namespace Slic3r::Domain

namespace Slic3r::Biz {
class ProjectInteractor;
class IMessageDialogProvider;
} // namespace Slic3r::Biz

/**
 * ColorSlicer: puts objects on a bed, scaling down the ones larger than it (files saved in
 * meters, or simply too large), and moves objects from one bed to another.
 */
namespace Slic3r::Biz::FitToBed {

struct Fit
{
    /// Uniform scale which makes the object fit the bed.
    double factor{1.};
    /// The object is 1000 times too large: its file is in meters (or written as such).
    bool from_meters{false};
};

struct BedGeometry
{
    Domain::Vec2d center;
    Domain::Vec2d size;
    /// 0 when the printer has no height limit.
    double max_height{0.};
};

/**
 * @brief Scale which makes an object of @p size fit a bed, nullopt when it fits already.
 * Dividing by 1000 is offered first when that makes it fit (meters written as millimeters),
 * otherwise the object is scaled down to 95 % of the limiting dimension.
 */
std::optional<Fit> oversize_fit(const Domain::Vec3d& size, const BedGeometry& bed);

/// @brief Center, size and height of @p bed, nullopt when the bed is not in @p project.
std::optional<BedGeometry> bed_geometry(const Domain::Project& project, const Domain::BedRef& bed);

/// @brief Bounding box of @p instance in the world.
Domain::BoundingBox3d instance_box(const Domain::ModelInstance& instance);

/**
 * @brief Matrix of an instance with @p matrix and world box @p box, scaled by @p factor
 * around the middle of its bottom, which is then put on @p target at height 0.
 */
Domain::Transform3d placed_matrix(
    const Domain::Transform3d& matrix,
    const Domain::BoundingBox3d& box,
    double factor,
    const Domain::Vec2d& target
);

/// @brief Every instance of the selected objects (whole objects for a volume selection).
Domain::ElementRefs selected_instances(ProjectInteractor& project_interactor);

/**
 * @brief Moves @p instances of the selected project onto @p bed and arranges them there with
 * the objects already on it. An instance larger than the bed is scaled down: at once with
 * @p fit_without_asking, after asking with @p dialog_provider, otherwise it is left as it is.
 */
void move_instances_to_bed(
    ProjectInteractor& project_interactor,
    const Domain::ElementRefs& instances,
    const Domain::BedRef& bed,
    IMessageDialogProvider* dialog_provider,
    UndoSnapshotType snapshot_type = UndoSnapshotType::Arrange,
    bool fit_without_asking        = false
);

/// @brief Instances of @p project which fit no bed of it, empty when some instance is on a bed.
Domain::ElementRefs instances_when_none_on_bed(ProjectInteractor& project_interactor, Domain::SelectionId project_id);

/// @brief Names of the beds of @p project ("Bed 2 - Prusa CORE One"), with their references.
std::vector<std::pair<std::string, Domain::BedRef>> bed_choices(const Domain::Project& project);

} // namespace Slic3r::Biz::FitToBed
