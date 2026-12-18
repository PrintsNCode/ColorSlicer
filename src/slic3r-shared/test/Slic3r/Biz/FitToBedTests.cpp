#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "Slic3r/Biz/FitToBed.hpp"

using Slic3r::Biz::FitToBed::BedGeometry;
using Slic3r::Biz::FitToBed::oversize_fit;
using Slic3r::Biz::FitToBed::placed_matrix;
using Slic3r::Domain::Vec2d;
using Slic3r::Domain::Vec3d;
using Catch::Matchers::WithinAbs;

// A CORE One bed.
static const BedGeometry bed{Vec2d{125., 110.}, Vec2d{250., 220.}, 270.};

TEST_CASE("ColorSlicer: an object which fits the bed is left alone", "[FitToBed][ColorSlicer]")
{
    CHECK(!oversize_fit(Vec3d{79., 154., 61.}, bed).has_value());
    CHECK(!oversize_fit(Vec3d{250., 220., 270.}, bed).has_value());
}

TEST_CASE("ColorSlicer: an object 1000 times too large is taken as saved in meters", "[FitToBed][ColorSlicer]")
{
    // Mr Burns of Teo: 79240 x 153788 x 61137 mm.
    const auto fit = oversize_fit(Vec3d{79240., 153788., 61137.}, bed);
    REQUIRE(fit.has_value());
    CHECK(fit->from_meters);
    CHECK_THAT(fit->factor, WithinAbs(0.001, 1e-12));
}

TEST_CASE("ColorSlicer: a large object is scaled down to fit the bed", "[FitToBed][ColorSlicer]")
{
    SECTION("A little too large")
    {
        const auto fit = oversize_fit(Vec3d{500., 100., 50.}, bed);
        REQUIRE(fit.has_value());
        CHECK(!fit->from_meters);
        CHECK_THAT(fit->factor, WithinAbs(0.95 * 0.5, 1e-9));
    }
    SECTION("Too large even in meters")
    {
        const auto fit = oversize_fit(Vec3d{1e6, 1e5, 1e5}, bed);
        REQUIRE(fit.has_value());
        CHECK(!fit->from_meters);
        CHECK_THAT(fit->factor, WithinAbs(0.95 * 250. / 1e6, 1e-12));
    }
    SECTION("Too tall")
    {
        const auto fit = oversize_fit(Vec3d{100., 100., 540.}, bed);
        REQUIRE(fit.has_value());
        CHECK_THAT(fit->factor, WithinAbs(0.95 * 0.5, 1e-9));
    }
    SECTION("Tiny in meters would be nothing: scaled to fit instead")
    {
        const auto fit = oversize_fit(Vec3d{1000., 500., 500.}, bed);
        REQUIRE(fit.has_value());
        CHECK(!fit->from_meters);
    }
}

TEST_CASE("ColorSlicer: a placed object stands on the middle of the bed", "[FitToBed][ColorSlicer]")
{
    Slic3r::Domain::Transform3d matrix = Slic3r::Domain::Transform3d::Identity();
    matrix.translate(Vec3d{50000., -30000., 20000.});
    // World box of a 79240 x 153788 x 61137 mm object placed by matrix (its mesh around 0).
    const Slic3r::Domain::BoundingBox3d box{
        Vec3d{50000. - 39620., -30000. - 76894., 20000. - 30568.5},
        Vec3d{50000. + 39620., -30000. + 76894., 20000. + 30568.5}
    };
    const auto placed = placed_matrix(matrix, box, 0.001, bed.center);

    const Vec3d bottom = placed * Vec3d{0., 0., -30568.5};
    CHECK_THAT(bottom.x(), WithinAbs(125., 1e-6));
    CHECK_THAT(bottom.y(), WithinAbs(110., 1e-6));
    CHECK_THAT(bottom.z(), WithinAbs(0., 1e-6));
    const Vec3d corner = placed * Vec3d{39620., 76894., 30568.5};
    CHECK_THAT(corner.x(), WithinAbs(125. + 39.62, 1e-6));
    CHECK_THAT(corner.y(), WithinAbs(110. + 76.894, 1e-6));
    CHECK_THAT(corner.z(), WithinAbs(61.137, 1e-6));
}
