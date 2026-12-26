#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"
#include "Slic3r/Biz/Preset/PrinterPresetSelector.hpp"
#include "Slic3r/Biz/Slicing/TestUtils.hpp"
#include "Slic3r/Domain/Model.hpp"

#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <optional>
#include <nlohmann/json.hpp>

using namespace Slic3r;
using namespace Slic3r::Biz::Format::ColorImport;
using Slic3r::Domain::TriangleSelector::TriangleStateType;

TEST_CASE("encode_leaf_state matches what the painting reader understands", "[colorimport]")
{
    CHECK(encode_leaf_state(0).empty());
    // values written by BambuStudio / OrcaSlicer
    CHECK(encode_leaf_state(1) == "4");
    CHECK(encode_leaf_state(2) == "8");
    CHECK(encode_leaf_state(3) == "0C");
    CHECK(encode_leaf_state(4) == "1C");
    CHECK(encode_leaf_state(16) == "DC");

    // Round trip through the real reader: every state decodes to exactly itself.
    for (unsigned state = 1; state <= MAX_TRIANGLE_STATE; ++state) {
        // Fresh volume every time: used_states accumulate across iterations.
        Domain::Model model = Test::generate_cubes(1, 1);
        Domain::ModelVolume& volume = *model.objects.front()->volumes.front();
        Domain::FacetsAnnotation& facets = volume.mm_segmentation_facets;
        facets.reserve(1);
        facets.set_triangle_from_string(0, encode_leaf_state(state));
        facets.shrink_to_fit();

        const std::vector<bool>& used = facets.get_data().used_states;
        INFO("state " << state);
        CHECK(used[state]);
        for (size_t other = 1; other < used.size(); ++other)
            if (other != state)
                CHECK_FALSE(used[other]);
    }

    // Out of range is clamped, never garbage.
    CHECK(encode_leaf_state(1000) == encode_leaf_state(MAX_TRIANGLE_STATE));
}

TEST_CASE("parse_color and to_hex", "[colorimport]")
{
    auto color = parse_color("#FF8000");
    REQUIRE(color);
    CHECK(*color == Rgba{255, 128, 0, 255});

    color = parse_color("ff8000");
    REQUIRE(color);
    CHECK(*color == Rgba{255, 128, 0, 255});

    color = parse_color("#11223344");
    REQUIRE(color);
    CHECK(*color == Rgba{0x11, 0x22, 0x33, 0x44});

    CHECK_FALSE(parse_color(""));
    CHECK_FALSE(parse_color("#"));
    CHECK_FALSE(parse_color("#FFF"));
    CHECK_FALSE(parse_color("#GG0000"));
    CHECK_FALSE(parse_color("#FF00000"));

    CHECK(to_hex(Rgba{255, 128, 0, 10}) == "#FF8000");
    CHECK(to_hex(*parse_color("#0a0B0c")) == "#0A0B0C");
}

TEST_CASE("nearest_index picks the closest color", "[colorimport]")
{
    const std::vector<Rgba> candidates{{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}};
    CHECK(nearest_index(Rgba{250, 10, 10}, candidates) == 0);
    CHECK(nearest_index(Rgba{10, 240, 20}, candidates) == 1);
    CHECK(nearest_index(Rgba{0, 20, 200}, candidates) == 2);
    CHECK(nearest_index(Rgba{240, 240, 250}, candidates) == 3);
    CHECK(distance_sq(Rgba{1, 2, 3}, Rgba{1, 2, 3}) == 0.);
}

TEST_CASE("PaletteBuilder keeps the most used colors", "[colorimport]")
{
    PaletteBuilder builder;
    const auto red   = builder.add(Rgba{255, 0, 0}, 1.);
    const auto green = builder.add(Rgba{0, 255, 0}, 5.);
    const auto red2  = builder.add(Rgba{255, 0, 0, 40}, 2.); // same RGB, other alpha
    const auto blue  = builder.add(Rgba{0, 0, 255}, 3.);
    CHECK(red == red2);
    CHECK(builder.size() == 3);

    const PaletteResult all = builder.build(4);
    REQUIRE(all.colors.size() == 3);
    CHECK(all.state_of_input[green] == 1);
    CHECK(all.state_of_input[red] == 2); // ties keep the order of the file
    CHECK(all.state_of_input[blue] == 3);

    const PaletteResult one = builder.build(1);
    REQUIRE(one.colors.size() == 1);
    CHECK(one.state_of_input[green] == 1);
    CHECK(one.state_of_input[red] == 1);
    CHECK(one.state_of_input[blue] == 1);

    CHECK(PaletteBuilder{}.build(4).colors.empty());
}

TEST_CASE("PaletteBuilder merges into a sensible neighbour", "[colorimport]")
{
    PaletteBuilder builder;
    const auto red    = builder.add(Rgba{255, 0, 0}, 10.);
    const auto blue   = builder.add(Rgba{0, 0, 255}, 9.);
    const auto orange = builder.add(Rgba{255, 140, 0}, 1.);
    const auto cyan   = builder.add(Rgba{0, 200, 255}, 1.);

    const PaletteResult result = builder.build(2);
    CHECK(result.state_of_input[red] == 1);
    CHECK(result.state_of_input[blue] == 2);
    CHECK(result.state_of_input[orange] == 1);
    CHECK(result.state_of_input[cyan] == 2);
}

TEST_CASE("PaletteBuilder quantizes continuous colors", "[colorimport]")
{
    // A scan: a hundred dark shades cover almost everything, a few small regions have other colors.
    PaletteBuilder builder;
    for (int i = 0; i < 100; ++i)
        builder.add(Rgba{static_cast<std::uint8_t>(10 + i % 10), static_cast<std::uint8_t>(10 + i / 10), 12}, 100.);
    const auto red    = builder.add(Rgba{220, 30, 30}, 1.);
    const auto orange = builder.add(Rgba{230, 140, 40}, 1.);
    const auto white  = builder.add(Rgba{240, 240, 240}, 1.);

    const PaletteResult result = builder.build(4);
    REQUIRE(result.colors.size() == 4);
    // The dark shades share one color, the small regions are not lost behind them.
    CHECK(result.state_of_input[0] == 1);
    CHECK(result.colors[0].r < 40);
    CHECK(result.state_of_input[red] != result.state_of_input[orange]);
    CHECK(result.state_of_input[red] != result.state_of_input[white]);
    CHECK(result.state_of_input[orange] != result.state_of_input[white]);
    CHECK(result.state_of_input[red] != 1);

    // A gradient with many shades still gives max_colors colors.
    PaletteBuilder gradient;
    for (int i = 0; i < 100; ++i)
        gradient.add(Rgba{static_cast<std::uint8_t>(i * 2), 0, 0}, 1.);
    CHECK(gradient.build(16).colors.size() == 16);
}

TEST_CASE("map_to_nearest", "[colorimport]")
{
    const std::vector<Rgba> source{{250, 0, 0}, {0, 0, 250}};
    const std::vector<Rgba> target{{0, 0, 255}, {255, 0, 0}};
    CHECK(map_to_nearest(source, target) == std::vector<unsigned>{2, 1});
    CHECK(map_to_nearest(source, {}) == std::vector<unsigned>{0, 0});
}

TEST_CASE("plan_extruders", "[colorimport]")
{
    const std::vector<Rgba> file{{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}, {255, 128, 0}};

    SECTION("everything fits: file order")
    {
        const ExtruderPlan plan = plan_extruders(file, {true, true, true, false, false}, 4);
        REQUIRE(plan.extruder_colors.size() == 3);
        CHECK(plan.extruder_colors[0] == file[0]);
        CHECK(plan.extruder_colors[2] == file[2]);
        CHECK(plan.extruder_of_file_color[0] == 1);
        CHECK(plan.extruder_of_file_color[2] == 3);
        CHECK(plan.extruder_of_file_color[3] >= 1); // unused colors still get a valid extruder
        CHECK(plan.extruder_of_file_color[4] == 1); // orange -> red
    }

    SECTION("only used filaments take extruders")
    {
        const ExtruderPlan plan = plan_extruders(file, {false, true, false, false, true}, 4);
        REQUIRE(plan.extruder_colors.size() == 2);
        CHECK(plan.extruder_colors[0] == file[1]);
        CHECK(plan.extruder_colors[1] == file[4]);
        CHECK(plan.extruder_of_file_color[1] == 1);
        CHECK(plan.extruder_of_file_color[4] == 2);
    }

    SECTION("more colors than extruders")
    {
        const ExtruderPlan plan = plan_extruders(file, {true, true, true, true, true}, 2);
        REQUIRE(plan.extruder_colors.size() == 2);
        CHECK(plan.extruder_of_file_color[3] == 2); // yellow is closer to green than to red
        CHECK(plan.extruder_of_file_color[4] == 1); // orange is closer to red
    }

    SECTION("single extruder")
    {
        const ExtruderPlan plan = plan_extruders(file, {true, true, true, true, true}, 1);
        for (const unsigned extruder : plan.extruder_of_file_color)
            CHECK(extruder == 1);
    }

    SECTION("degenerate inputs")
    {
        CHECK(plan_extruders(file, {}, 3).extruder_colors.size() == 3);
        CHECK(plan_extruders(file, {false, false, false, false, false}, 4).extruder_colors.empty());
        CHECK(plan_extruders(file, {}, 0).extruder_colors.empty());
        CHECK(plan_extruders({}, {}, 4).extruder_of_file_color.empty());
    }
}

TEST_CASE("plan_added_colors shares the extruder of a similar color", "[colorimport][ColorSlicer]")
{
    const std::vector<std::optional<Rgba>>
        extruders{Rgba{230, 30, 30}, std::nullopt, Rgba{250, 250, 250}};

    const AddedColorsPlan plan =
        plan_added_colors({{255, 255, 255}, {240, 20, 20}}, {}, extruders, {1});
    CHECK(plan.extruder_of_file_color == std::vector<unsigned>{3, 1});
    CHECK(plan.taken.empty());

    // Two blues of one file stay apart, only one of them is the blue which is already there.
    const Rgba blue{0, 90, 220}, other_blue{10, 95, 210};
    const AddedColorsPlan blues =
        plan_added_colors({other_blue, blue}, {}, {blue, std::nullopt}, {1});
    CHECK(blues.extruder_of_file_color == std::vector<unsigned>{2, 1});
    REQUIRE(blues.taken.size() == 1);
    CHECK(blues.taken.front() == std::pair<std::size_t, Rgba>{1, other_blue});
}

TEST_CASE(
    "plan_added_colors gives free extruders to the other colors",
    "[colorimport][ColorSlicer]"
)
{
    const Rgba red{230, 30, 30}, blue{0, 0, 255}, green{0, 200, 0}, gray{128, 128, 128};
    const std::vector<std::optional<Rgba>> extruders{red, std::nullopt, std::nullopt};

    // The color the model does not use takes no extruder.
    const AddedColorsPlan plan =
        plan_added_colors({gray, blue, green, red}, {false, true, true, true}, extruders, {1, 2});
    CHECK(plan.extruder_of_file_color == std::vector<unsigned>{0, 2, 3, 1});
    CHECK(plan.taken == std::vector<std::pair<std::size_t, Rgba>>{{1, blue}, {2, green}});

    // Only the free ones are taken, the nearest color is for the rest.
    const Rgba dark_blue{0, 0, 120};
    const AddedColorsPlan full = plan_added_colors({green, blue, dark_blue}, {}, extruders, {1});
    CHECK(full.extruder_of_file_color[0] == 2);
    CHECK(full.extruder_of_file_color[1] != 0);
    CHECK(full.extruder_of_file_color[1] != 3);
    REQUIRE(full.taken.size() == 1);
    CHECK(full.taken.front() == std::pair<std::size_t, Rgba>{1, green});

    // Nothing is printed yet and there is one extruder: it prints all of them.
    const AddedColorsPlan single = plan_added_colors({green, blue}, {}, {std::nullopt}, {0});
    CHECK(single.extruder_of_file_color == std::vector<unsigned>{1, 1});
}

TEST_CASE(
    "plan_added_colors changes only extruders which print nothing",
    "[colorimport][ColorSlicer]"
)
{
    const Rgba red{230, 30, 30}, white{250, 250, 250}, gray{128, 128, 128}, blue{0, 0, 255};
    // Nothing is printed with the extruders 2 and 3, the second one has a color which may be shared.
    const std::vector<std::optional<Rgba>> extruders{red, white, std::nullopt};

    SECTION("a free one with the color of the file keeps it")
    {
        const AddedColorsPlan plan = plan_added_colors({gray, white}, {}, extruders, {1, 2});
        CHECK(plan.extruder_of_file_color == std::vector<unsigned>{3, 2});
        CHECK(plan.taken == std::vector<std::pair<std::size_t, Rgba>>{{2, gray}});
        CHECK(plan.merged == 0);
    }

    SECTION("otherwise it gets another one")
    {
        const AddedColorsPlan plan = plan_added_colors({gray, blue}, {}, extruders, {2, 1});
        CHECK(plan.extruder_of_file_color == std::vector<unsigned>{3, 2});
        CHECK(plan.merged == 0);
    }

    SECTION("the colors without room are counted")
    {
        const AddedColorsPlan plan = plan_added_colors({gray, blue}, {}, {red, white}, {});
        CHECK(plan.extruder_of_file_color[0] != 0);
        CHECK(plan.merged == 2);
    }

    SECTION("a shade is not the same color")
    {
        const Rgba lavender{201, 192, 228};
        const AddedColorsPlan plan = plan_added_colors({lavender}, {}, extruders, {2});
        CHECK(plan.extruder_of_file_color == std::vector<unsigned>{3});
    }
}

TEST_CASE("connect_material_colors reads the color of every loaded filament", "[colorimport]")
{
    const nlohmann::json printer = nlohmann::json::parse(R"({
        "tools": {
            "0": {"material_package_instance": {"package": {"material": {"type": "PLA",
                  "primary_color": {"color_rgba": "#008fbeff"}}}}},
            "1": {"material_package_instance": {"package": {"material": {"type": "PETG"}}}},
            "2": {"material_package_instance": null},
            "3": {"material_package_instance": {"package": {"material": {"type": "PLA",
                  "primary_color": {"color_rgba": "#FF8000"}}}}},
            "4": {"material_package_instance": {"package": {"material": {"type": "PLA",
                  "primary_color": {"color_rgba": "not a color"}}}}},
            "9": {"material_package_instance": {"package": {"material": {"type": "PLA",
                  "primary_color": {"color_rgba": "#00ff00ff"}}}}},
            "0.1": {"material_package_instance": {"package": {"material": {"type": "PLA",
                  "primary_color": {"color_rgba": "#00ff00ff"}}}}}
        }
    })");
    const std::vector<std::string> colors =
        Slic3r::Biz::Preset::PrinterPresetSelector::connect_material_colors(printer, 5);
    CHECK(colors == std::vector<std::string>{"#008FBE", "", "", "#FF8000", ""});
    CHECK(Slic3r::Biz::Preset::PrinterPresetSelector::connect_material_colors(nlohmann::json::object(), 2)
          == std::vector<std::string>{"", ""});
}

TEST_CASE("plan_slots keeps loaded filaments and puts the other colors in free slots", "[colorimport]")
{
    // The project of the log: white in 1 ... yellow in 7, pink in 8; slot 3 (PVA green) unused.
    const std::vector<Rgba> current{
        {0xD1, 0xD3, 0xD5}, {0xC1, 0x2E, 0x1F}, {0x00, 0xFF, 0x11}, {0x00, 0x00, 0x00},
        {0x00, 0x78, 0xBF}, {0xB1, 0x55, 0x33}, {0xFE, 0xC6, 0x00}, {0xE8, 0xAF, 0xCF}};
    const std::vector<bool> used{true, true, false, true, true, true, true, true};
    // The printer reports yellow in 1 and red in 8 only.
    std::vector<std::optional<Rgba>> loaded(8);
    loaded[0] = Rgba{0xFF, 0xCE, 0x02};
    loaded[7] = Rgba{0xFF, 0x00, 0x00};

    const SlotPlan plan = plan_slots(current, used, loaded);
    // Yellow of the model goes to the loaded yellow, the dark red of the model (C12E1F) to the loaded
    // bright red (FF0000): the most similar filament, it can be changed by hand afterwards.
    CHECK(plan.new_slot_of_old[6] == 1);
    CHECK(plan.new_slot_of_old[1] == 8);
    // Loaded filaments keep their color.
    CHECK(plan.slot_colors[0] == Rgba{0xFF, 0xCE, 0x02});
    CHECK(plan.slot_colors[7] == Rgba{0xFF, 0x00, 0x00});
    // White and pink lost their slot to a loaded filament: they go to free slots and keep their color.
    const unsigned white = plan.new_slot_of_old[0];
    const unsigned pink  = plan.new_slot_of_old[7];
    CHECK(white != 1);
    CHECK(pink != 8);
    CHECK(white != pink);
    CHECK(plan.slot_colors[white - 1] == current[0]);
    CHECK(plan.slot_colors[pink - 1] == current[7]);
    // Black, blue and brown stay where they are.
    CHECK(plan.new_slot_of_old[3] == 4);
    CHECK(plan.new_slot_of_old[4] == 5);
    CHECK(plan.new_slot_of_old[5] == 6);
    CHECK(plan.merged.empty());
    // Every used color has its own slot.
    std::vector<unsigned> targets;
    for (size_t i = 0; i < used.size(); ++i)
        if (used[i])
            targets.push_back(plan.new_slot_of_old[i]);
    std::sort(targets.begin(), targets.end());
    CHECK(std::adjacent_find(targets.begin(), targets.end()) == targets.end());
}

TEST_CASE("plan_slots merges only when the colors do not fit", "[colorimport]")
{
    const std::vector<Rgba> current{{255, 255, 255}, {0, 0, 0}};
    std::vector<std::optional<Rgba>> loaded(2);
    loaded[0] = Rgba{255, 0, 0};
    loaded[1] = Rgba{0, 0, 255};
    const SlotPlan plan = plan_slots(current, {true, true}, loaded);
    CHECK(plan.merged.size() == 2);
    CHECK(plan.to_load.empty());

    // Nothing known: nothing moves, nothing to load beyond the used colors themselves.
    const SlotPlan none = plan_slots(current, {true, false}, std::vector<std::optional<Rgba>>(2));
    CHECK(none.new_slot_of_old == std::vector<unsigned>{1, 2});
    CHECK(none.merged.empty());
}

TEST_CASE("plan_slots does not pair neighbouring colors", "[colorimport]")
{
    // An orange model color with a red spool loaded and a free slot: it keeps its own slot.
    const std::vector<Rgba> current{{255, 128, 0}, {0, 0, 0}};
    std::vector<std::optional<Rgba>> loaded(2);
    loaded[1] = Rgba{255, 0, 0};
    const SlotPlan plan = plan_slots(current, {true, false}, loaded);
    CHECK(plan.new_slot_of_old[0] == 1);
}

TEST_CASE("connect_material_colors finds the color of any material", "[colorimport]")
{
    const nlohmann::json printer = nlohmann::json::parse(R"({
        "tools": {
            "0": {"material_package_instance": {"package": {"material": {"type": "PVA", "color": "#F5F5DC"}}}},
            "1": {"material_package_instance": {"package": {"material": {"type": "PETG-CF",
                  "secondary_color": {"color_rgba": "#00ff00ff"}, "colors": [{"hex": "#222222"}]}}}},
            "2": {"material_package_instance": {"color_rgba": "#123456ff", "package": {"material": {"type": "ASA"}}}}
        }
    })");
    const std::vector<std::string> colors =
        Slic3r::Biz::Preset::PrinterPresetSelector::connect_material_colors(printer, 3);
    CHECK(colors == std::vector<std::string>{"#F5F5DC", "#222222", "#123456"});
}
