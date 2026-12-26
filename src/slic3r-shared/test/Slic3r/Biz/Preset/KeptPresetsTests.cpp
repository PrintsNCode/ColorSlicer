// ColorSlicer: the presets of a 3MF which differ from the installed ones are kept by the project.
// The installed presets must be there next to them, and they must be there after picking others.

#include "Slic3r/Biz/Preset/KeptPresets.hpp"

#include "ProjectInteractorFixtures.hpp"

#include "Slic3r/Biz/Preset/IO/PresetSaver.hpp"
#include "Slic3r/Biz/Preset/PresetInteractor.hpp"
#include "Slic3r/Domain/ConfigContainer.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

using namespace Slic3r;
using Biz::Preset::PresetItem;
using Domain::FDMConfigLocation;
using Domain::Preset::PresetKind;
using Domain::Preset::PresetOrigin;

namespace {

/// The items of the lists which are copied, so they can be compared later.
using Items = std::vector<PresetItem>;

struct KeptPresetsFixture : LoadedProjectInteractorFixture
{
    static constexpr double FILE_DENSITY = 1.99;

    KeptPresetsFixture()
    {
        preset_dialog_manager.operation = Biz::Preset::PresetDiffOperation::Discard;
        new_project_with_extruders(3);
    }

    void new_project_with_extruders(size_t count)
    {
        project_interactor.new_project();
        // The XL configs of the test bundle have no printer presets, so a CORE One gets more tools.
        auto config =
            workbench.preset_bundle().printer_configs.at(find_printer_config_id("c1-default"));
        config.tool_count = count;
        config.tools.resize(count, config.tools.front());
        REQUIRE(presets().select_external_printer_config(config));
        REQUIRE(selected().materials.size() == count);

        installed_prints    = items(presets().print_presets());
        installed_materials = items(presets().material_presets().at(0));
        installed_tools     = items(presets().tool_presets().at(0));
        REQUIRE(installed_prints.size() > 1);
        REQUIRE(installed_materials.size() > 1);
    }

    Biz::Preset::PresetInteractor& presets()
    {
        return project_interactor.preset_interactor();
    }

    const Domain::Preset::SelectedPreset& selected()
    {
        return presets().selected_printer_preset();
    }

    static Items items(const auto& presets)
    {
        Items result;
        for (size_t index = 0; index < presets.items().size(); ++index) {
            result.push_back(presets.items().at(index));
        }
        return result;
    }

    static Items kept(Items items)
    {
        std::erase_if(items, [](const PresetItem& item) { return !item.preset_runtime_only(); });
        return items;
    }

    static std::set<std::string> ids(const Items& items)
    {
        std::set<std::string> result;
        for (const PresetItem& item : items) {
            CHECK(result.insert(item.id).second);
        }
        return result;
    }

    static bool contains_all(const Items& items, const Items& expected)
    {
        return std::ranges::includes(ids(items), ids(expected));
    }

    Items material_items(size_t slot)
    {
        return items(presets().material_presets().at(slot));
    }

    double density(size_t slot)
    {
        return selected().materials.at(slot).config_box().items.opt("filament_density").get<double>();
    }

    void set_value(FDMConfigLocation location, int index, const std::string& key, auto value)
    {
        presets().set_preset_value(location, index, key, [&](auto& item) { item.set(value); });
    }

    /**
     * @brief Opens a file made with other print settings, and another filament in the extruder 1.
     * @param installed_printer Tells whether the printer of the file is an installed one.
     */
    void open_file(bool installed_printer)
    {
        set_value(FDMConfigLocation::Print, 0, "brim_width", 3.5);
        set_value(FDMConfigLocation::Filament, 0, "filament_density", FILE_DENSITY);
        auto metadata     = selected().metadata();
        const auto config = selected().config();
        if (!installed_printer) {
            metadata.hw_config.id               = "project-printer";
            metadata.hw_config.name             = "Project printer";
            metadata.hw_config.visual.thumbnail = "project-printer.png";
        }
        REQUIRE(project_interactor.new_project_with_preset(metadata, config).has_value());
        REQUIRE(
            workbench.preset_bundle().printer_configs.contains(selected().hw_config.id)
            == installed_printer
        );
    }

    Items installed_prints;
    Items installed_materials;
    Items installed_tools;
};

} // namespace

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: the installed presets are listed next to the ones of the file",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    open_file(GENERATE(true, false));

    // Only what is different in the file is kept.
    CHECK(selected().printer.origin == PresetOrigin::System);
    CHECK(selected().print.origin == PresetOrigin::Runtime);
    CHECK(selected().tools.at(0).origin == PresetOrigin::System);
    CHECK(selected().materials.at(0).origin == PresetOrigin::Runtime);
    CHECK(selected().materials.at(1).origin == PresetOrigin::System);
    CHECK(density(0) == FILE_DENSITY);

    const Items prints = items(presets().print_presets());
    CHECK(prints.size() == installed_prints.size() + 1);
    CHECK(contains_all(prints, installed_prints));
    CHECK(contains_all(items(presets().tool_presets().at(0)), installed_tools));
    // The filament of the file is there for every extruder with the same nozzle.
    for (const size_t slot : {0, 1, 2}) {
        const Items materials = material_items(slot);
        CHECK(materials.size() == installed_materials.size() + 1);
        CHECK(contains_all(materials, installed_materials));
        REQUIRE(kept(materials).size() == 1);
        CHECK(kept(materials).front().id == selected().materials.at(0).id);
    }
}

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: the filament of the file can be selected again",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    open_file(GENERATE(true, false));
    const std::string file_print    = selected().print.id;
    const std::string file_material = selected().materials.at(0).id;

    SECTION("after another filament")
    {
        presets().select_material_preset(0, installed_materials.back().id, true);
        CHECK(selected().materials.at(0).origin == PresetOrigin::System);
        CHECK(density(0) != FILE_DENSITY);

        presets().select_material_preset(0, file_material, true);
        CHECK(density(0) == FILE_DENSITY);
    }

    SECTION("on another extruder")
    {
        presets().select_material_preset(2, file_material, true);
        CHECK(density(2) == FILE_DENSITY);
    }

    SECTION("after another print preset")
    {
        presets().select_print_preset(installed_prints.back().id);
        REQUIRE(selected().print.origin == PresetOrigin::System);
        // Another print preset is no reason to lose the filament.
        CHECK(selected().materials.at(0).id == file_material);
        CHECK(density(0) == FILE_DENSITY);

        presets().select_material_preset(0, installed_materials.back().id, true);
        presets().select_print_preset(file_print);
        REQUIRE(selected().print.id == file_print);
        CHECK(selected().materials.at(0).id == installed_materials.back().id);
        presets().select_material_preset(0, file_material, true);
        CHECK(density(0) == FILE_DENSITY);
    }
}

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: the print presets of the file go together",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    set_value(FDMConfigLocation::Tool, 0, "perimeters", 7);
    open_file(GENERATE(true, false));
    const std::string file_print = selected().print.id;
    const std::string file_tool  = selected().tools.at(0).id;
    REQUIRE(selected().tools.at(0).origin == PresetOrigin::Runtime);
    CHECK(contains_all(items(presets().tool_presets().at(0)), installed_tools));

    presets().select_print_preset(installed_prints.back().id);
    REQUIRE(selected().tools.at(0).id != file_tool);
    CHECK(kept(items(presets().tool_presets().at(0))).empty());

    presets().select_print_preset(file_print);
    CHECK(selected().tools.at(0).id == file_tool);
    const auto perimeters = selected().tools.at(0).config_box().overrides.get("perimeters");
    REQUIRE(perimeters.has_value());
    CHECK(perimeters->get<int>() == 7);
}

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: a print preset of the file offers what the one it was made from does",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    for (const PresetItem& print : installed_prints) {
        INFO(print.name);
        presets().select_print_preset(print.id);
        const Items tools = items(presets().tool_presets().at(0));

        // As a preset saved by a user who is not here.
        auto metadata     = selected().metadata();
        const auto config = selected().config();
        metadata.print.features[Biz::Preset::IO::FEATURE_BASED_ID]      = metadata.print.id;
        metadata.print.features[Biz::Preset::IO::FEATURE_BASED_ROOT_ID] = metadata.print.root_id;
        metadata.print.id      = "user-print";
        metadata.print.root_id = "user-print-root";
        metadata.print.name    = "My print";
        REQUIRE(project_interactor.new_project_with_preset(metadata, config).has_value());

        REQUIRE(selected().print.id == "user-print");
        REQUIRE(selected().print.origin == PresetOrigin::Runtime);
        CHECK(ids(items(presets().tool_presets().at(0))) == ids(tools));
        project_interactor.remove_project(project_interactor.selected_project_id());
    }
}

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: the filaments of a type are the installed ones, not the ones of the file",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    open_file(GENERATE(true, false));
    const std::string file_material = selected().materials.at(0).id;
    const std::string type          = presets().selected_material_type(0);
    REQUIRE(!type.empty());

    presets().select_materials_by_type({type, "", ""});

    CHECK(selected().materials.at(0).origin == PresetOrigin::System);
    CHECK(presets().selected_material_type(0) == type);
    CHECK(density(0) != FILE_DENSITY);
    REQUIRE(kept(material_items(0)).size() == 1);
    CHECK(kept(material_items(0)).front().id == file_material);
}

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: saving a preset leaves the lists of a project from a file as they were",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    open_file(GENERATE(true, false));
    const std::string file_print    = selected().print.id;
    const std::string file_material = selected().materials.at(0).id;

    // The presets are evaluated again when one is saved.
    preset_dialog_manager.new_name = "My filament";
    set_value(FDMConfigLocation::Filament, 1, "filament_density", 1.11);
    presets().save_user_preset(PresetKind::FdmMaterial, 1);

    CHECK(selected().print.id == file_print);
    CHECK(selected().materials.at(0).id == file_material);
    CHECK(selected().materials.at(1).origin == PresetOrigin::User);
    CHECK(density(0) == FILE_DENSITY);
    CHECK(density(1) == 1.11);
    CHECK(contains_all(items(presets().print_presets()), installed_prints));
    for (const size_t slot : {0, 1, 2}) {
        const Items materials = material_items(slot);
        // The saved one is new.
        CHECK(materials.size() == installed_materials.size() + 2);
        CHECK(contains_all(materials, installed_materials));
        CHECK(kept(materials).size() == 1);
    }
}

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: a printer preset of the file has the installed presets below it",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    const std::string installed_printer = selected().printer.id;
    set_value(FDMConfigLocation::Printer, 0, "z_offset", 0.25);
    set_value(FDMConfigLocation::Tool, 0, "perimeters", 7);
    open_file(GENERATE(true, false));
    const std::string file_printer  = selected().printer.id;
    const std::string file_print    = selected().print.id;
    const std::string file_tool     = selected().tools.at(0).id;
    const std::string file_material = selected().materials.at(0).id;

    CHECK(selected().printer.origin == PresetOrigin::Runtime);
    CHECK(file_printer != installed_printer);
    CHECK(items(presets().printer_presets()).size() > 1);
    CHECK(contains_all(items(presets().print_presets()), installed_prints));
    for (const size_t slot : {0, 1, 2}) {
        CHECK(contains_all(material_items(slot), installed_materials));
    }
    // An installed print preset below it works like below the installed printer preset.
    presets().select_print_preset(installed_prints.back().id);
    CHECK(selected().printer.origin == PresetOrigin::Runtime);
    CHECK(contains_all(material_items(0), installed_materials));
    CHECK(density(0) == FILE_DENSITY);
    presets().select_print_preset(file_print);

    // The other presets of the file do not need its printer preset.
    presets().select_printer_preset(selected().hw_config.id, installed_printer);
    CHECK(selected().printer.origin == PresetOrigin::System);
    CHECK(selected().print.id == file_print);
    CHECK(selected().tools.at(0).id == file_tool);
    CHECK(selected().materials.at(0).id == file_material);
    CHECK(density(0) == FILE_DENSITY);
    CHECK(contains_all(items(presets().print_presets()), installed_prints));
    CHECK(contains_all(items(presets().tool_presets().at(0)), installed_tools));
    for (const size_t slot : {0, 1, 2}) {
        CHECK(material_items(slot).size() == installed_materials.size() + 1);
    }
}

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: picking the printer keeps the presets of the file",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    open_file(GENERATE(true, false));
    const std::string hw_config_id  = selected().hw_config.id;
    const std::string file_print    = selected().print.id;
    const std::string file_material = selected().materials.at(0).id;
    const std::string type          = presets().selected_material_type(0);

    // Its config is shared with other projects, so the project gets a copy with another id.
    const auto config = selected().hw_config;
    REQUIRE(presets().select_external_printer_config(config, {"", type, ""}, true));
    REQUIRE(selected().hw_config.id != hw_config_id);

    CHECK(selected().print.id == file_print);
    CHECK(selected().print.origin == PresetOrigin::Runtime);
    CHECK(selected().materials.at(0).id == file_material);
    CHECK(density(0) == FILE_DENSITY);
    CHECK(selected().materials.at(1).origin == PresetOrigin::System);
    CHECK(contains_all(items(presets().print_presets()), installed_prints));
    for (const size_t slot : {0, 1, 2}) {
        CHECK(material_items(slot).size() == installed_materials.size() + 1);
        CHECK(contains_all(material_items(slot), installed_materials));
    }
}

TEST_CASE_METHOD(
    KeptPresetsFixture,
    "ColorSlicer: another nozzle lists its presets below the ones of the file",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    new_project_with_extruders(1);
    const Domain::SelectionId own_project = project_interactor.selected_project_id();
    open_file(true);
    // The config is only used here, so it is changed without getting another id.
    const Domain::SelectionId file_project = project_interactor.selected_project_id();
    project_interactor.remove_project(own_project);
    project_interactor.select_project(file_project);
    const std::string hw_config_id  = selected().hw_config.id;
    const std::string file_print    = selected().print.id;
    const std::string file_material = selected().materials.at(0).id;

    REQUIRE(presets().select_printer_tool_item(0, "0.6", true));
    REQUIRE(selected().hw_config.id == hw_config_id);
    REQUIRE(selected().hw_config.tools.front().id == "0.6");

    const auto material_ids = [this](const std::string& print_id)
    {
        std::set<std::string> result;
        const auto view = presets().get_material_presets_view(
            project_interactor.selected_project_id(),
            selected().hw_config.id,
            selected().printer.id,
            print_id,
            0
        );
        for (const auto& [material, is_runtime] : view.items()) {
            result.insert(material.get().id);
        }
        return result;
    };
    // The installed print presets for this nozzle know the filaments for it.
    std::set<std::set<std::string>> expected;
    for (const PresetItem& print : items(presets().print_presets())) {
        if (!print.preset_runtime_only()) {
            expected.insert(material_ids(print.id));
        }
    }
    REQUIRE(!expected.empty());
    CHECK(expected.contains(material_ids(file_print)));
    CHECK(material_ids(file_print).contains(file_material));
}

TEST_CASE(
    "ColorSlicer: the filaments of a file share an id only with the same settings",
    "[KeptPresets][preset][ColorSlicer]"
)
{
    using Biz::Preset::RuntimePresets;
    const RuntimePresets::HwConfingPrinterPrintKey key{"config", "printer", "print"};
    Domain::Preset::HwPrinterConfig hw_config;
    hw_config.technology = Domain::PrinterTechnology::FFF;
    hw_config.tool_count = 2;
    hw_config.tools.resize(2);

    RuntimePresets::MaterialPreset pla;
    pla.kind   = PresetKind::FdmMaterial;
    pla.id     = "pla";
    pla.name   = "PLA";
    pla.origin = PresetOrigin::Runtime;
    pla.values = Domain::FilamentSettings{};

    RuntimePresets runtime;
    CHECK(Biz::Preset::KeptPresets::material_id(runtime, key, pla, false) == "pla");
    CHECK(Biz::Preset::KeptPresets::material_id(runtime, key, pla, true) != "pla");

    // The first extruder had to get another id, the second one gets the same.
    RuntimePresets::MaterialPreset renamed = pla;
    renamed.id                             = "new id";
    runtime.add_material(key, hw_config, 0, renamed);
    CHECK(Biz::Preset::KeptPresets::material_id(runtime, key, pla, true) == "new id");

    RuntimePresets::MaterialPreset other = renamed;
    other.name                           = "Other PLA";
    CHECK(Biz::Preset::KeptPresets::material_id(runtime, key, other, false) != "new id");
}
