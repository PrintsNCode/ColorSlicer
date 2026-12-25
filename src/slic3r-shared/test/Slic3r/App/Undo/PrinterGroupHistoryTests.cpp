#include "Slic3r/App/Undo/PrinterGroupHistory.hpp"

#include <catch2/catch_test_macros.hpp>

using Slic3r::App::Undo::ExtruderColors;
using Slic3r::App::Undo::LayerCodes;
using Slic3r::App::Undo::PrinterGroupHistory;
using ColorHistory = PrinterGroupHistory<ExtruderColors>;
using Colors       = ColorHistory::Values;

namespace {

constexpr Slic3r::Domain::SelectionId GROUP = 10;
constexpr Slic3r::Domain::SelectionId OTHER = 20;

} // namespace

TEST_CASE(
    "ColorSlicer: undoing the step that changed the colors brings them back",
    "[undo][ColorSlicer]"
)
{
    ColorHistory history;
    history.on_step_added(1, {{GROUP, {"red", "blue"}}});
    history.on_step_added(2, {{GROUP, {"red", "blue"}}});

    // A color picked by hand makes no step. Then the colors are synced.
    history.before_change({{GROUP, {"red", "green"}}});
    history.on_step_added(3, {{GROUP, {"white", "black"}}});
    CHECK(
        history.on_step_selected(2, {{GROUP, {"white", "black"}}})
        == Colors{{GROUP, {"red", "green"}}}
    );

    SECTION("Redo")
    {
        CHECK(
            history.on_step_selected(3, {{GROUP, {"red", "green"}}})
            == Colors{{GROUP, {"white", "black"}}}
        );
    }

    SECTION("The colors picked on both sides stay")
    {
        CHECK(
            history.on_step_selected(3, {{GROUP, {"pink", "green"}}})
            == Colors{{GROUP, {"white", "black"}}}
        );
        CHECK(
            history.on_step_selected(1, {{GROUP, {"white", "gray"}}})
            == Colors{{GROUP, {"pink", "green"}}}
        );
        CHECK(
            history.on_step_selected(3, {{GROUP, {"pink", "green"}}})
            == Colors{{GROUP, {"white", "gray"}}}
        );
    }

    SECTION("Another step replaces the undone one")
    {
        history.on_step_added(4, {{GROUP, {"red", "green"}}});
        CHECK(
            history.on_step_selected(1, {{GROUP, {"red", "gold"}}})
            == Colors{{GROUP, {"red", "gold"}}}
        );
        CHECK(
            history.on_step_selected(4, {{GROUP, {"red", "gold"}}})
            == Colors{{GROUP, {"red", "gold"}}}
        );
    }
}

TEST_CASE(
    "ColorSlicer: undoing any other step leaves the colors as they are",
    "[undo][ColorSlicer]"
)
{
    ColorHistory history;
    history.on_step_added(1, {{GROUP, {"red"}}});
    history.on_step_added(2, {{GROUP, {"blue"}}});
    history.on_step_added(3, {{GROUP, {"blue"}}});

    CHECK(history.on_step_selected(1, {{GROUP, {"green"}}}) == Colors{{GROUP, {"green"}}});
    CHECK(history.on_step_selected(3, {{GROUP, {"green"}}}) == Colors{{GROUP, {"green"}}});

    // The step was going to change the colors, they are the same.
    history.before_change({{GROUP, {"green"}}});
    history.on_step_added(4, {{GROUP, {"green"}}});
    CHECK(history.on_step_selected(3, {{GROUP, {"pink"}}}) == Colors{{GROUP, {"pink"}}});
}

TEST_CASE("ColorSlicer: colors of the printer groups are undone apart", "[undo][ColorSlicer]")
{
    ColorHistory history;
    history.on_step_added(1, {{GROUP, {"red"}}, {OTHER, {"white"}}});
    history.before_change({{GROUP, {"red"}}, {OTHER, {"white"}}});
    history.on_step_added(2, {{GROUP, {"blue"}}, {OTHER, {"white"}}});

    // The color of the other group was picked after the sync, undoing the sync does not touch it.
    CHECK(
        history.on_step_selected(1, {{GROUP, {"blue"}}, {OTHER, {"gold"}}})
        == Colors{{GROUP, {"red"}}, {OTHER, {"gold"}}}
    );
    CHECK(
        history.on_step_selected(2, {{GROUP, {"red"}}, {OTHER, {"gold"}}})
        == Colors{{GROUP, {"blue"}}, {OTHER, {"gold"}}}
    );
}

TEST_CASE(
    "ColorSlicer: undo brings back the colors of what is no longer there",
    "[undo][ColorSlicer]"
)
{
    ColorHistory history;
    history.on_step_added(1, {{GROUP, {"red", "blue", "green"}}, {OTHER, {"white"}}});

    SECTION("A deleted printer group")
    {
        history.on_step_added(2, {{GROUP, {"red", "blue", "green"}}});
        CHECK(
            history.on_step_selected(1, {{GROUP, {"red", "blue", "green"}}})
            == Colors{{GROUP, {"red", "blue", "green"}}, {OTHER, {"white"}}}
        );
    }

    SECTION("Extruders of a printer with more of them")
    {
        history.on_step_added(2, {{GROUP, {"gold"}}, {OTHER, {"white"}}});
        CHECK(
            history.on_step_selected(1, {{GROUP, {"gold"}}, {OTHER, {"white"}}})
            == Colors{{GROUP, {"gold", "blue", "green"}}, {OTHER, {"white"}}}
        );
    }
}

TEST_CASE("ColorSlicer: undo before the step of the new colors is there", "[undo][ColorSlicer]")
{
    // A file is added: its colors are set, but its objects are still being arranged.
    ColorHistory history;
    history.on_step_added(1, {{GROUP, {"red"}}});
    history.on_step_added(2, {{GROUP, {"red"}}});
    history.before_change({{GROUP, {"red"}}});
    CHECK(history.on_step_selected(1, {{GROUP, {"blue"}}}) == Colors{{GROUP, {"red"}}});
}

TEST_CASE("ColorSlicer: undo brings back the layer codes of a deleted bed", "[undo][ColorSlicer]")
{
    using Slic3r::Domain::CustomGCode::Info;
    using Slic3r::Domain::CustomGCode::Mode;
    using Slic3r::Domain::CustomGCode::Type;
    const auto pause = [](double z)
    { return Info{Mode::SingleExtruder, {{z, Type::PausePrint, 1, "", ""}}}; };
    PrinterGroupHistory<LayerCodes> history;
    history.on_step_added(1, {{GROUP, {{1, pause(5.)}, {2, pause(8.)}}}});
    history.on_step_added(2, {{GROUP, {{1, pause(5.)}}}});

    // The pause of the bed which is still there was removed by hand.
    const auto result = history.on_step_selected(1, {{GROUP, {{1, std::nullopt}}}});
    CHECK(result.at(GROUP) == LayerCodes{{1, std::nullopt}, {2, pause(8.)}});
}
