// ColorSlicer: colors of the files added to a project, "Sync colors from printer" and undoing both.

#include "Slic3r/Biz/ModelColors.hpp"

#include "Preset/ProjectInteractorFixtures.hpp"

#include "Slic3r/App/Scene/IGizmo.hpp"
#include "Slic3r/App/Scene/IGizmoController.hpp"
#include "Slic3r/App/Undo/Store.hpp"
#include "Slic3r/Biz/Algorithms/ModelObject.hpp"
#include "Slic3r/Biz/Algorithms/TriangleMesh.hpp"
#include "Slic3r/Biz/Algorithms/TriangleSelector.hpp"
#include "Slic3r/Biz/Connect/ConnectMessageHandler.hpp"
#include "Slic3r/Biz/ExtruderInteractor.hpp"
#include "Slic3r/Biz/FileLoadingLogic.hpp"
#include "Slic3r/Biz/FileOpen/ArchiveTestUtils.hpp"
#include "Slic3r/Biz/Format/3mf.hpp"
#include "Slic3r/Biz/IMessageDialogProvider.hpp"
#include "Slic3r/Biz/JsonValueJson.hpp"
#include "Slic3r/Biz/Network/MockHttp.hpp"
#include "Slic3r/Biz/Network/MockHttpFactory.hpp"
#include "Slic3r/Biz/PhysicalPrinter/PhysicalPrinterInteractor.hpp"
#include "Slic3r/Biz/PhysicalPrinter/PhysicalPrinterStorage.hpp"
#include "Slic3r/Biz/Preset/IPrinterPresetSelectorListener.hpp"
#include "Slic3r/Biz/ProjectSettingsInteractor.hpp"
#include "Slic3r/Biz/Scene/SceneInteractor.hpp"
#include "Slic3r/Directories.hpp"
#include "Slic3r/Domain/ConfigContainer.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/TestUtils/DispatchUtils.hpp"
#include "Slic3r/TestUtils/TestTempDir.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <vector>

using namespace Slic3r;
using Biz::UndoSnapshotType;
using Domain::ModelObject;
using Domain::ModelVolume;
using Domain::ModelVolumeType;
using Domain::TriangleSelector::TriangleStateType;

namespace {

using Strings = std::vector<std::string>;
using Flags   = std::vector<bool>;

struct NoGizmos final : App::Scene::IGizmoController
{
    void deactivate_current_tool() override {}

    void activate_tool(App::Scene::ToolType) override {}

    App::Scene::ToolType current_tool_type() const override
    {
        return App::Scene::ToolType::None;
    }

    App::Undo::ToolsState tools_state() const override
    {
        return {};
    }

    void set_tools_state(const App::Undo::ToolsState&) override {}

    App::Scene::NodePickResults repick() const override
    {
        return {};
    }
};

/// The user picks extruders in the dialog of the sync.
struct PickedExtruders final : Biz::IMessageDialogProvider
{
    void show_yesno_dialog(const std::string&, const std::string&, const YesNoCallback&) override {}

    void show_rich_yesno_dialog(
        const std::string&,
        const std::string&,
        const std::string&,
        const YesNoCallback&,
        const CheckBoxCheckedCallback&
    ) override
    {}

    void show_yesnocancel_dialog(
        const std::string&,
        const std::string&,
        const Button&,
        const Button&,
        const Button&
    ) override
    {}

    void show_info_dialog(const std::string&, const std::string&, bool) override {}

    void show_warning_dialog(const std::string&, const std::string&) override {}

    void show_error_dialog(const std::string&, const std::string&) override {}

    std::optional<Biz::StepLoadDialogResult>
    show_load_step_dialog(const std::string&, double, double, bool) override
    {
        return std::nullopt;
    }

    void show_color_mapping_dialog(
        const std::string&,
        const std::string&,
        const std::vector<ColorMappingRow>& shown_rows,
        const std::vector<ColorMappingTarget>&,
        const std::function<void(std::optional<std::vector<int>>)>& callback
    ) override
    {
        rows = shown_rows;
        callback(extruders);
    }

    std::vector<ColorMappingRow> rows;
    std::optional<std::vector<int>> extruders; ///< 0-based, by row
};

/// The project interactor reads the data folder when it is created.
struct DataDirScope
{
    DataDirScope()
    {
        Slic3r::set_data_dir(Tests::get_datadir().string());
    }
};

/// A new project on a printer with five extruders, with the undo of the application.
struct ModelColorsFixture :
    DataDirScope,
    LoadedProjectInteractorFixture,
    Biz::IProjectsChangedListener
{
    ModelColorsFixture()
    {
        auto owned_store = std::make_unique<App::Undo::Store>(project_interactor);
        store            = owned_store.get();
        store->set_gizmo_controller(&gizmos);
        project_interactor.set_undo_provider(std::move(owned_store));
        new_project_with_five_extruders();
        set_colors({"#FF0000", "#111111", "#222222", "#333333", "#444444"});
        undo().take_snapshot(UndoSnapshotType::SelectPrinterPreset);
        project_interactor.add_listener<Biz::IProjectsChangedListener>(this);
    }

    ~ModelColorsFixture() override
    {
        project_interactor.remove_listener<Biz::IProjectsChangedListener>(this);
    }

    void new_project_with_five_extruders()
    {
        project_interactor.new_project();
        // The XL configs of the test bundle have no printer presets, so a CORE One gets more tools.
        single_extruder_id = find_printer_config_id("c1-default");
        auto config        = workbench.preset_bundle().printer_configs.at(single_extruder_id);
        config.tool_count  = 5;
        config.tools.resize(5, config.tools.front());
        REQUIRE(project_interactor.preset_interactor().select_external_printer_config(config));
        REQUIRE(slot_count() == 5);
    }

    void on_geometry_only_imported() override
    {
        notifications.emplace_back("geometry");
    }

    void on_geometry_and_colors_imported() override
    {
        notifications.emplace_back("geometry and colors");
    }

    void on_colors_do_not_fit(const Strings& file_names) override
    {
        moved.insert(moved.end(), file_names.begin(), file_names.end());
    }

    Biz::IUndoProvider& undo()
    {
        return *store;
    }

    size_t step_count()
    {
        return store->get_undo_stack(project_interactor.selected_project_id())
            .get_snapshots()
            .size();
    }

    void go_back()
    {
        REQUIRE(undo().is_undo_possible());
        undo().select_snapshot(Biz::UndoSnapshotSelection::Prev{});
    }

    void go_forward()
    {
        REQUIRE(undo().is_redo_possible());
        undo().select_snapshot(Biz::UndoSnapshotSelection::Next{});
    }

    const Domain::Preset::SelectedPreset& preset()
    {
        return project_interactor.selected_config_container().selected_preset();
    }

    size_t slot_count()
    {
        return preset().hw_config.material_slot_count();
    }

    Strings colors()
    {
        return project_interactor.selected_config_container()
            .project_settings()
            .items.opt("extruder_colour")
            .get<Strings>();
    }

    void set_colors(const Strings& colors)
    {
        project_interactor.project_settings_interactor().set_colors_from_connect(
            project_interactor.selected_project_id(),
            project_interactor.selected_config_container_id(),
            colors
        );
    }

    void pick_color(int slot, const std::string& color)
    {
        project_interactor.project_settings_interactor().set_color_from_user(
            project_interactor.selected_project_id(),
            project_interactor.selected_config_container_id(),
            slot,
            color
        );
    }

    Flags enabled()
    {
        Flags result;
        for (size_t slot = 0; slot < slot_count(); ++slot) {
            result.push_back(preset().is_extruder_enabled(slot));
        }
        return result;
    }

    Domain::Model& model()
    {
        return project_interactor.selected_project().model();
    }

    /// A cube on the bed, 0 leaves it without an extruder.
    ModelObject& add_cube(int extruder)
    {
        const Domain::ElementRefs refs = project_interactor.scene_interactor().new_object_from_mesh(
            Biz::Algorithms::TriangleMesh::make_cube(10., 10., 10.),
            "cube"
        );
        REQUIRE(refs.size() == 1);
        ModelObject& object =
            *project_interactor.selected_project().find_object_by_id(refs.front().object_id);
        object.object_settings.items.opt("extruder").set(extruder);
        undo().take_snapshot(UndoSnapshotType::AddCube);
        return object;
    }

    /// The model of a 3MF with a cube, @p painted are the attributes of its first triangle.
    static std::string
    cube_model(const std::string& resources, const std::string& object, const std::string& painted)
    {
        return fmt::format(
            R"(<?xml version="1.0" encoding="UTF-8"?>
<model unit="millimeter" xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02">
 <resources>{}<object id="1" type="model" {}><mesh>
  <vertices><vertex x="0" y="0" z="0"/><vertex x="10" y="0" z="0"/>
   <vertex x="10" y="10" z="0"/><vertex x="0" y="10" z="0"/>
   <vertex x="0" y="0" z="10"/><vertex x="10" y="0" z="10"/>
   <vertex x="10" y="10" z="10"/><vertex x="0" y="10" z="10"/></vertices>
  <triangles><triangle v1="0" v2="2" v3="1" {}/><triangle v1="0" v2="3" v3="2"/>
   <triangle v1="4" v2="5" v3="6"/><triangle v1="4" v2="6" v3="7"/>
   <triangle v1="0" v2="1" v3="5"/><triangle v1="0" v2="5" v3="4"/>
   <triangle v1="1" v2="2" v3="6"/><triangle v1="1" v2="6" v3="5"/>
   <triangle v1="2" v2="3" v3="7"/><triangle v1="2" v2="7" v3="6"/>
   <triangle v1="3" v2="0" v3="4"/><triangle v1="3" v2="4" v3="7"/></triangles>
 </mesh></object></resources>
 <build><item objectid="1"/></build>
</model>)",
            resources,
            object,
            painted
        );
    }

    /**
     * @brief A file of BambuStudio with an object of the extruder 3, one of its triangles is painted with
     * the extruder 2. Nothing has the color of the extruder 1.
     */
    fs::path
    foreign_file(const std::string& painted = "#0000FF", const std::string& object = "#FF0000")
    {
        return Biz::FileOpen::Tests::write_zip(
            temp.path() / fs::unique_path("foreign-%%%%-%%%%.3mf"),
            {{"3D/3dmodel.model", cube_model("", "", R"(paint_color="8")")},
             {"Metadata/project_settings.config",
              fmt::format(R"({{"filament_colour": ["#FF0101", "{}", "{}"]}})", painted, object)},
             {"Metadata/model_settings.config",
              R"(<config><object id="1"><metadata key="extruder" value="3"/></object></config>)"}}
        );
    }

    /// A file of a CAD application: one object, one color.
    fs::path cad_file(const std::string& color)
    {
        return Biz::FileOpen::Tests::write_zip(
            temp.path() / fs::unique_path("cad-%%%%-%%%%.3mf"),
            {{"3D/3dmodel.model",
              cube_model(
                  fmt::format(
                      R"(<basematerials id="9"><base name="A" displaycolor="{}"/></basematerials>)",
                      color
                  ),
                  R"(pid="9" pindex="0")",
                  ""
              )}}
        );
    }

    /// @param added Objects in the files, 0 for one in every file.
    void import(std::vector<fs::path> paths, size_t added = 0)
    {
        const size_t object_count = model().objects.size() + (added > 0 ? added : paths.size());
        const size_t steps        = step_count();
        std::optional<Biz::FileOpen::FileLoadResult> result;
        project_interactor.load_models_to_project(
            std::move(paths),
            false,
            [&result](Biz::FileOpen::FileLoadResult r) { result = r; }
        );
        REQUIRE(
            Tests::dispatch_until(main_thread_dispatcher, [&result] { return result.has_value(); })
        );
        REQUIRE(*result == Biz::FileOpen::FileLoadResult::Loaded);
        REQUIRE(model().objects.size() == object_count);
        // The step is added when the new objects are arranged.
        REQUIRE(
            Tests::dispatch_until(main_thread_dispatcher, [&] { return step_count() > steps; })
        );
    }

    void add_part(const fs::path& path, ModelVolumeType type)
    {
        const ModelObject& object = *model().objects.front();
        project_interactor.scene_interactor().set_object_selection(
            {Biz::Scene::SelectionMode::Instance,
             {Domain::ElementRef{object.id().id, object.instances.front()->id().id}}}
        );
        bool done = false;
        project_interactor.load_volumes_to_selected_object(
            {path},
            type,
            [&done](Biz::FileOpen::FileLoadResult) { done = true; }
        );
        REQUIRE(Tests::dispatch_until(main_thread_dispatcher, [&done] { return done; }));
        REQUIRE(object.volumes.size() == 2);
    }

    Domain::BedInstance& bed()
    {
        return *project_interactor.selected_config_container().bed_instances().front();
    }

    void set_layer_code(Domain::CustomGCode::Type type, int extruder)
    {
        project_interactor.scene_interactor().update_custom_gcode(
            {project_interactor.selected_project_id(), bed().id().id},
            {Domain::CustomGCode::Mode::MultiAsSingle, {{2., type, extruder, "", ""}}}
        );
    }

    /// The extruder of the only code, 0 without one.
    int layer_extruder()
    {
        const auto& codes = bed().custom_gcode;
        return codes.has_value() && codes->gcodes.size() == 1 ? codes->gcodes.front().extruder : 0;
    }

    const ModelVolume& last_volume()
    {
        return *model().objects.back()->volumes.back();
    }

    /// 0 without an own one.
    static int extruder(const ModelVolume& volume)
    {
        const auto item = volume.volume_settings.overrides.get("extruder");
        return item.has_value() ? item->get<int>() : 0;
    }

    static int extruder(const ModelObject& object)
    {
        return object.object_settings.items.opt("extruder").get<int>();
    }

    static std::string painting(const ModelVolume& volume, int triangle = 0)
    {
        return volume.mm_segmentation_facets.get_triangle_as_string(triangle);
    }

    static void paint(ModelVolume& volume, const std::vector<TriangleStateType>& triangles)
    {
        Biz::Algorithms::TriangleSelector selector(volume.mesh());
        for (size_t i = 0; i < triangles.size(); ++i) {
            selector.set_facet(static_cast<int>(i), triangles[i]);
        }
        volume.mm_segmentation_facets.set_data(selector.serialize());
    }

    ::Tests::TestTempDir temp;
    NoGizmos gizmos;
    App::Undo::Store* store{nullptr}; ///< Owned by the project interactor.
    std::string single_extruder_id;
    Strings notifications;
    Strings moved; ///< Files added to another printer group than the selected one.
};

} // namespace

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: a 3MF added to other models keeps its colors",
    "[ModelColors][ColorSlicer]"
)
{
    add_cube(1);

    SECTION("a color no extruder has switches on another one")
    {
        import({foreign_file()});

        // Red is there already. The red the model does not use (extruder 1 of the file) takes nothing.
        CHECK(extruder(last_volume()) == 1);
        CHECK(painting(last_volume()) == "8");
        CHECK(colors() == Strings{"#FF0000", "#0000FF", "#222222", "#333333", "#444444"});
        CHECK(enabled() == Flags{true, true, false, false, false});
        CHECK(notifications == Strings{"geometry and colors"});

        // The same file again needs nothing else.
        import({foreign_file()});
        CHECK(painting(last_volume()) == "8");
        CHECK(enabled() == Flags{true, true, false, false, false});
    }

    SECTION("the extruders in use keep their colors")
    {
        project_interactor.preset_interactor().set_enabled_extruders(
            {true, true, false, true, false}
        );

        import({foreign_file("#FFFFFF", "#303030")});

        // The object is nearly as dark as the extruder 4, white goes to the first one switched off.
        CHECK(extruder(last_volume()) == 4);
        CHECK(painting(last_volume()) == "0C");
        CHECK(colors() == Strings{"#FF0000", "#111111", "#FFFFFF", "#333333", "#444444"});
        CHECK(enabled() == Flags{true, true, true, true, false});
    }

    SECTION("an extruder which prints nothing may change, also when it is on")
    {
        project_interactor.preset_interactor().set_enabled_extruders(Flags(5, true));
        set_colors({"#FF0000", "#FFFFFF", "#00FF00", "#1111AA", "#FFFF00"});

        import({foreign_file("#0000FF", "#FFFFFF")});

        CHECK(extruder(last_volume()) == 2);
        CHECK(painting(last_volume()) == "0C");
        CHECK(colors() == Strings{"#FF0000", "#FFFFFF", "#0000FF", "#1111AA", "#FFFF00"});
        CHECK(enabled() == Flags(5, true));
        CHECK(moved.empty());
    }

    SECTION("undo and redo bring the colors and the extruders back")
    {
        const Strings before = colors();
        import({foreign_file()});
        const Strings after = colors();
        REQUIRE(after != before);

        go_back();
        CHECK(model().objects.size() == 1);
        CHECK(colors() == before);
        CHECK(enabled() == Flags{true, false, false, false, false});

        go_forward();
        CHECK(model().objects.size() == 2);
        CHECK(colors() == after);
        CHECK(enabled() == Flags{true, true, false, false, false});
    }
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: a file with one color keeps it",
    "[ModelColors][ColorSlicer]"
)
{
    add_cube(1);
    project_interactor.preset_interactor().set_enabled_extruders({true, true, false, false, false});
    set_colors({"#FF0000", "#FFFFFF"});

    SECTION("a CAD application")
    {
        import({cad_file("#F8F8F8")});
        CHECK(extruder(last_volume()) == 2);
        import({cad_file("#0000FF")});
        CHECK(extruder(last_volume()) == 3);
        import({cad_file("#0000FF"), cad_file("#00FF00")});
        CHECK(extruder(last_volume()) == 4);
        CHECK(colors() == Strings{"#FF0000", "#FFFFFF", "#0000FF", "#00FF00", "#444444"});
        CHECK(enabled() == Flags{true, true, true, true, false});
    }

    SECTION("BambuStudio with one filament")
    {
        const auto path = Biz::FileOpen::Tests::write_zip(
            temp.path() / "one_filament.3mf",
            {{"3D/3dmodel.model", cube_model("", "", "")},
             {"Metadata/project_settings.config", R"({"filament_colour": ["#00FF00"]})"},
             {"Metadata/model_settings.config", R"(<config><object id="1"/></config>)"}}
        );
        import({path});
        CHECK(extruder(*model().objects.back()) == 3);
        CHECK(colors().at(2) == "#00FF00");
    }
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: an added OBJ keeps its colors",
    "[ModelColors][ColorSlicer]"
)
{
    add_cube(1);

    import({Tests::get_datadir() / "test_obj" / "color_vertex.obj"});

    REQUIRE(last_volume().is_mm_painted());
    const Flags flags = Biz::ModelColors::printing_extruders(
        project_interactor.selected_config_container(),
        {model().objects.back()}
    );
    CHECK(std::ranges::count(flags, true) > 1);
    CHECK(flags == enabled());
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: 3MF added to an empty project set the extruders to their colors",
    "[ModelColors][ColorSlicer]"
)
{
    const fs::path blue_and_green = foreign_file("#0000FF", "#00FF00");

    SECTION("only one, added by a tool of the MCP server")
    {
        const Strings before = colors();
        import({blue_and_green});

        CHECK(extruder(last_volume()) == 2);
        CHECK(painting(last_volume()) == "4");
        CHECK(colors() == Strings{"#0000FF", "#00FF00", "#222222", "#333333", "#444444"});
        CHECK(enabled() == Flags{true, true, false, false, false});

        go_back();
        CHECK(model().objects.empty());
        CHECK(colors() == before);
    }

    SECTION("a new project")
    {
        import({blue_and_green, foreign_file("#FFFF00", "#00FF00")});

        CHECK(colors() == Strings{"#0000FF", "#00FF00", "#FFFF00", "#333333", "#444444"});
        CHECK(enabled() == Flags{true, true, true, false, false});
        const ModelVolume& first = *model().objects.front()->volumes.front();
        CHECK(extruder(first) == 2);
        CHECK(painting(first) == "4");
        CHECK(extruder(last_volume()) == 2);
        CHECK(painting(last_volume()) == "0C");
    }

    SECTION("the extruders which are on go first")
    {
        project_interactor.preset_interactor().set_enabled_extruders(
            {false, true, false, true, false}
        );
        import({blue_and_green, foreign_file("#FFFF00", "#00FF00")});

        CHECK(colors() == Strings{"#FFFF00", "#0000FF", "#222222", "#00FF00", "#444444"});
        CHECK(enabled() == Flags{true, true, false, true, false});
    }
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: an added PrusaSlicer 3MF keeps its colors",
    "[ModelColors][ColorSlicer]"
)
{
    // Yellow with blue infill, painted with green. Its second object has no extruder: red prints it.
    set_colors({"#FF0000", "#0000FF", "#00FF00", "#FFFF00", "#444444"});
    const fs::path path = temp.path() / "native.3mf";
    ModelObject& cube   = add_cube(4);
    cube.object_settings.overrides.set("infill_extruder", 2);
    paint(*cube.volumes.front(), {TriangleStateType::Extruder3});
    add_cube(0);
    Slic3r::store_3mf(path.string(), project_interactor.selected_project());
    new_project_with_five_extruders();
    set_colors({"#FFFFFF", "#111111", "#222222", "#333333", "#444444"});
    add_cube(1);
    REQUIRE(model().objects.size() == 1);

    import({path}, 2);

    CHECK(colors() == Strings{"#FFFFFF", "#FF0000", "#0000FF", "#00FF00", "#FFFF00"});
    CHECK(enabled() == Flags(5, true));
    const ModelObject& added = *model().objects.at(1);
    CHECK(extruder(added) == 5);
    CHECK(added.object_settings.overrides.get("infill_extruder")->get<int>() == 3);
    CHECK(painting(*added.volumes.front()) == "1C");
    CHECK(extruder(*model().objects.at(2)) == 2);
    CHECK(notifications == Strings{"geometry and colors"});
    CHECK(moved.empty());

    // The same file again changes nothing.
    import({path}, 2);
    CHECK(extruder(*model().objects.at(3)) == 5);
    CHECK(project_interactor.selected_project().config_containers().size() == 1);
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: a model whose colors do not fit gets a printer group",
    "[ModelColors][ColorSlicer]"
)
{
    const auto groups = [this]() -> const Domain::Project::ConfigContainerList&
    { return project_interactor.selected_project().config_containers(); };
    const auto colors_of = [](const Domain::ConfigContainer& group)
    { return group.project_settings().items.opt("extruder_colour").get<Strings>(); };
    const auto group_of = [this](size_t object)
    { return model().objects.at(object)->instances.front()->get_last_bed().config_container_id; };

    // Four extruders print, one is free.
    const Strings used{"#FF0000", "#FFFFFF", "#FFFF00", "#FF00FF", "#444444"};
    set_colors(used);
    for (const int extruder : {1, 2, 3, 4}) {
        add_cube(extruder);
    }
    const Domain::SelectionId first = project_interactor.selected_config_container_id();
    const fs::path file             = foreign_file("#0000FF", "#00FF00");

    import({file});

    REQUIRE(groups().size() == 2);
    const Domain::ConfigContainer& second = *groups().back();
    CHECK(colors_of(*groups().front()) == used);
    CHECK(group_of(4) == second.id().id);
    CHECK(extruder(last_volume()) == 2);
    CHECK(painting(last_volume()) == "4");
    CHECK(colors_of(second).at(0) == "#0000FF");
    CHECK(colors_of(second).at(1) == "#00FF00");
    CHECK(
        second.selected_preset().hw_config.id == groups().front()->selected_preset().hw_config.id
    );
    CHECK(second.selected_preset().is_extruder_enabled(1));
    CHECK_FALSE(second.selected_preset().is_extruder_enabled(2));
    CHECK(project_interactor.selected_config_container_id() == second.id().id);
    REQUIRE(moved.size() == 1);

    SECTION("undo and redo")
    {
        go_back();
        CHECK(model().objects.size() == 4);
        CHECK(groups().size() == 1);
        CHECK(colors() == used);

        go_forward();
        REQUIRE(groups().size() == 2);
        CHECK(colors_of(*groups().back()).at(0) == "#0000FF");
        CHECK(colors_of(*groups().back()).at(1) == "#00FF00");
        CHECK(group_of(4) == groups().back()->id().id);
    }

    SECTION("the group is used again")
    {
        project_interactor.select_config_container(first);
        import({file});
        CHECK(groups().size() == 2);
        CHECK(group_of(5) == second.id().id);

        // A color more fits in the first one.
        project_interactor.select_config_container(first);
        import({cad_file("#00FFFF")});
        CHECK(groups().size() == 2);
        CHECK(group_of(6) == first);
        CHECK(colors_of(*groups().front()).at(4) == "#00FFFF");
    }

    SECTION("files added at once go where their colors fit")
    {
        project_interactor.select_config_container(first);
        import({cad_file("#FF0000"), file, foreign_file("#123456", "#ABCDEF")});
        CHECK(groups().size() == 2);
        CHECK(group_of(5) == first);
        CHECK(group_of(6) == second.id().id);
        CHECK(group_of(7) == second.id().id);
        CHECK(colors_of(second).at(2) == "#123456");
        CHECK(colors_of(second).at(3) == "#ABCDEF");
        CHECK(project_interactor.selected_config_container_id() == first);
    }
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: a model added to an empty printer group sets its colors",
    "[ModelColors][ColorSlicer]"
)
{
    add_cube(1);
    const Strings first = colors();
    project_interactor.add_config_container();
    undo().take_snapshot(UndoSnapshotType::AddConfigContainer);
    project_interactor.preset_interactor().set_enabled_extruders(Flags(5, true));

    import({foreign_file("#0000FF", "#00FF00")});

    CHECK(project_interactor.selected_project().config_containers().size() == 2);
    CHECK(colors().at(0) == "#0000FF");
    CHECK(colors().at(1) == "#00FF00");
    CHECK(
        project_interactor.selected_project()
            .config_containers()
            .front()
            ->project_settings()
            .items.opt("extruder_colour")
            .get<Strings>()
        == first
    );
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: objects of a file with more colors than extruders keep theirs",
    "[ModelColors][ColorSlicer]"
)
{
    // Two printer groups of a PrusaSlicer project, five colors each.
    const Strings left{"#FF0000", "#00FF00", "#0000FF", "#FFFF00", "#FF00FF"};
    const Strings right{"#800000", "#008000", "#FFFFFF", "#808080", "#00FFFF"};
    const auto add_painted = [this]
    {
        ModelObject& cube               = add_cube(1);
        Domain::ModelInstance& instance = *cube.instances.front();
        instance.set_offset(bed().transformation.get_offset() + Domain::Vec3d{50., 50., 0.});
        paint(
            *cube.volumes.front(),
            {TriangleStateType::Extruder2,
             TriangleStateType::Extruder3,
             TriangleStateType::Extruder4,
             TriangleStateType::Extruder5}
        );
    };
    set_colors(left);
    add_painted();
    project_interactor.add_config_container();
    set_colors(right);
    add_painted();
    const fs::path path = temp.path() / "two_groups.3mf";
    Slic3r::store_3mf(path.string(), project_interactor.selected_project());

    new_project_with_five_extruders();
    set_colors({"#123456", "#111111", "#222222", "#333333", "#444444"});
    add_cube(1);

    import({path}, 2);

    const auto& groups = project_interactor.selected_project().config_containers();
    REQUIRE(groups.size() == 3);
    std::set<Strings> found;
    for (size_t g = 1; g < 3; ++g) {
        found.insert(groups.at(g)->project_settings().items.opt("extruder_colour").get<Strings>());
    }
    CHECK(found == std::set<Strings>{left, right});
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: pasted objects keep their colors",
    "[ModelColors][ColorSlicer]"
)
{
    set_colors({"#0000FF", "#00FF00", "#FFFFFF", "#333333", "#444444"});
    ModelObject& cube = add_cube(0);
    paint(*cube.volumes.front(), {TriangleStateType::Extruder2});
    const Domain::SelectionId source = project_interactor.selected_project_id();
    const auto copy                  = [&]
    {
        project_interactor.scene_interactor().set_object_selection(
            {Biz::Scene::SelectionMode::Instance,
             {Domain::ElementRef{cube.id().id, cube.instances.front()->id().id}}}
        );
        project_interactor.clipboard_interactor().copy(source);
    };
    const auto paste = [this]
    {
        const size_t steps = step_count();
        project_interactor.clipboard_interactor().paste(project_interactor.selected_project_id());
        REQUIRE(
            Tests::dispatch_until(main_thread_dispatcher, [&] { return step_count() > steps; })
        );
    };
    copy();

    SECTION("in the same printer group nothing changes")
    {
        const Strings before = colors();
        paste();
        REQUIRE(model().objects.size() == 2);
        CHECK(extruder(*model().objects.back()) == 0);
        CHECK(painting(last_volume()) == "8");
        CHECK(colors() == before);
    }

    SECTION("in another project")
    {
        new_project_with_five_extruders();
        set_colors({"#FF0000", "#111111", "#222222", "#333333", "#444444"});
        add_cube(1);

        paste();

        REQUIRE(model().objects.size() == 2);
        CHECK(extruder(*model().objects.back()) == 2);
        CHECK(painting(last_volume()) == "0C");
        CHECK(colors() == Strings{"#FF0000", "#0000FF", "#00FF00", "#333333", "#444444"});

        go_back();
        CHECK(model().objects.size() == 1);
        CHECK(colors() == Strings{"#FF0000", "#111111", "#222222", "#333333", "#444444"});
    }

    SECTION("in another printer group")
    {
        project_interactor.add_config_container();
        undo().take_snapshot(UndoSnapshotType::AddConfigContainer);
        set_colors({"#FF0000", "#111111", "#222222", "#333333", "#444444"});

        paste();

        REQUIRE(model().objects.size() == 2);
        CHECK(colors().at(0) == "#0000FF");
        CHECK(colors().at(1) == "#00FF00");
        CHECK(extruder(*model().objects.back()) == 1);
        CHECK(painting(last_volume()) == "8");
    }
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: colors of a 3MF added into an object",
    "[ModelColors][ColorSlicer]"
)
{
    add_cube(1);

    SECTION("a part keeps them")
    {
        add_part(foreign_file("#0000FF", "#00FF00"), ModelVolumeType::MODEL_PART);

        CHECK(extruder(last_volume()) == 3);
        CHECK(painting(last_volume()) == "8");
        CHECK(colors() == Strings{"#FF0000", "#0000FF", "#00FF00", "#333333", "#444444"});
        CHECK(enabled() == Flags{true, true, true, false, false});
    }

    SECTION("nothing is printed with a modifier, it changes the settings")
    {
        const Strings before = colors();
        add_part(foreign_file("#0000FF", "#00FF00"), ModelVolumeType::PARAMETER_MODIFIER);

        CHECK(extruder(last_volume()) == 0);
        CHECK_FALSE(last_volume().is_mm_painted());
        CHECK(colors() == before);
        CHECK(enabled() == Flags{true, false, false, false, false});
    }
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: a file read without a project keeps its extruders",
    "[ModelColors][ColorSlicer]"
)
{
    // The command line with a printer profile.
    const auto model_of_file =
        Biz::FileLoadingLogic::read_model_from_file(foreign_file().string(), nullptr);
    REQUIRE(model_of_file.has_value());
    project_interactor.scene_interactor().add_new_objects(model_of_file->objects);
    REQUIRE(extruder(last_volume()) == 3);
    REQUIRE(painting(last_volume()) == "8");

    SECTION("the printer has them")
    {
        Biz::ModelColors::fit_to_extruders(project_interactor);
        CHECK(extruder(last_volume()) == 3);
        CHECK(painting(last_volume()) == "8");
    }

    SECTION("the printer has less, but enough for the colors")
    {
        auto config       = workbench.preset_bundle().printer_configs.at(single_extruder_id);
        config.tool_count = 2;
        config.tools.resize(2, config.tools.front());
        REQUIRE(project_interactor.preset_interactor().select_external_printer_config(config));
        Biz::ModelColors::fit_to_extruders(project_interactor);
        CHECK(extruder(last_volume()) == 2);
        CHECK(painting(last_volume()) == "4");
    }

    SECTION("the printer has one")
    {
        select_printer_config(single_extruder_id);
        Biz::ModelColors::fit_to_extruders(project_interactor);
        CHECK(extruder(last_volume()) == 0);
        CHECK_FALSE(last_volume().is_mm_painted());
    }
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: a 3MF with invalid UUID is loaded",
    "[ModelColors][ColorSlicer]"
)
{
    std::string text = cube_model("", R"(p:UUID="00000001-not-an-uuid")", "");
    const std::string ns{R"(xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02")"};
    text.replace(
        text.find(ns),
        ns.size(),
        ns + R"( xmlns:p="http://schemas.microsoft.com/3dmanufacturing/production/2015/06")"
    );
    const auto path =
        Biz::FileOpen::Tests::write_zip(temp.path() / "uuid.3mf", {{"3D/3dmodel.model", text}});

    add_cube(1);
    import({path});
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: undo brings back the colors of the extruders",
    "[ModelColors][ColorSlicer]"
)
{
    add_cube(1);
    const Strings before = colors();

    SECTION("a printer with fewer extruders")
    {
        select_printer_config(single_extruder_id);
        undo().take_snapshot(UndoSnapshotType::SelectPrinterPreset);
        REQUIRE(slot_count() == 1);

        go_back();
        REQUIRE(slot_count() == 5);
        CHECK(colors() == before);
    }

    SECTION("a deleted printer group")
    {
        const Domain::SelectionId first = project_interactor.selected_config_container_id();
        project_interactor.add_config_container();
        undo().take_snapshot(UndoSnapshotType::AddConfigContainer);
        set_colors({"#ABCDEF"});
        project_interactor.select_config_container(first);
        undo().take_snapshot(UndoSnapshotType::SelectBed);
        project_interactor.remove_config_container(first);
        undo().take_snapshot(UndoSnapshotType::DeleteConfigContainer);
        REQUIRE(colors() != before);

        go_back();
        project_interactor.select_config_container(first);
        CHECK(colors() == before);
    }

    SECTION("a color picked by hand is not undone with another step")
    {
        add_cube(1);
        pick_color(0, "#00FF00");
        go_back();
        CHECK(colors().front() == "#00FF00");
    }
}

TEST_CASE_METHOD(
    ModelColorsFixture,
    "ColorSlicer: undo leaves the pauses and tool changes of the layers",
    "[ModelColors][ColorSlicer]"
)
{
    using Domain::CustomGCode::Type;
    add_cube(1);
    set_layer_code(Type::PausePrint, 1);
    add_cube(1);

    SECTION("another step")
    {
        go_back();
        CHECK(layer_extruder() == 1);
        go_forward();
        CHECK(layer_extruder() == 1);
    }

    SECTION("a deleted bed")
    {
        Biz::Scene::SceneInteractor& scene = project_interactor.scene_interactor();
        const Domain::SelectionId group    = project_interactor.selected_config_container_id();
        const size_t first                 = bed().id().id;
        scene.add_bed_instance(group);
        undo().take_snapshot(UndoSnapshotType::AddBed);
        scene.remove_bed_instance({group, first});
        undo().take_snapshot(UndoSnapshotType::DeleteBed);
        REQUIRE(bed().id().id != first);

        go_back();
        REQUIRE(bed().id().id == first);
        CHECK(layer_extruder() == 1);
    }

    SECTION("the extruders are edited")
    {
        set_layer_code(Type::ToolChange, 2);
        undo().before_colors_change();
        project_interactor.extruder_interactor().merge_extruders(
            project_interactor.selected_project_id(),
            project_interactor.selected_config_container_id(),
            {{2, 1}},
            {true, false, false, false, false}
        );
        undo().take_snapshot(UndoSnapshotType::EditExtruders);
        REQUIRE(layer_extruder() == 1);

        go_back();
        CHECK(layer_extruder() == 2);
    }
}

namespace {

/// The printer of a Connect account with a head per nozzle, the filaments are the ones of @ref select_printer().
struct ColorSyncFixture : ModelColorsFixture, Biz::Preset::IPrinterPresetSelectorListener
{
    static constexpr const char* UUID = "c0105e75-0000-0000-0000-000000000001";

    ColorSyncFixture()
    {
        using namespace Slic3r::Biz::Network;
        configure_http_factory_with_mock();
        MockHttpProvider::get().set_create_fn(
            [this](IHttp::RequestMethod, const std::string& url, IHttp::RetryFn retry_fn)
            {
                auto http = std::make_unique<MockHttp>(url, std::move(retry_fn));
                http->set_perform_override_fn(
                    [body = printer_list.dump()](MockHttp* performed, const HttpRetryOpt&)
                    { performed->invoke_complete(body, 200); }
                );
                return http;
            }
        );
        printers()
            .printer_preset_selector()
            .add_listener<Biz::Preset::IPrinterPresetSelectorListener>(this);
    }

    ~ColorSyncFixture() override
    {
        printers()
            .printer_preset_selector()
            .remove_listener<Biz::Preset::IPrinterPresetSelectorListener>(this);
        Biz::PhysicalPrinter::PhysicalPrinterStorage storage;
        if (storage.all_printers().contains(UUID)) {
            storage.remove_one(UUID);
        }
    }

    void on_printer_preset_selection_warning(const std::string& message) override
    {
        warnings.push_back(message);
    }

    Biz::PhysicalPrinter::PhysicalPrinterInteractor& printers()
    {
        return project_interactor.physical_printer_interactor();
    }

    /// @param colors of the loaded filaments, an empty one for a head without a filament.
    void select_printer(const std::vector<double>& nozzles, const Strings& colors)
    {
        const auto configs = workbench.preset_bundle().printer_configs | std::views::values;
        const auto found   = std::ranges::find_if(
            configs,
            [](const Domain::Preset::HwPrinterConfig& config)
            { return config.material_slot_count() == 1 && config.tools.front().id == "0.4HF"; }
        );
        REQUIRE(found != std::ranges::end(configs));
        const Domain::Preset::HwPrinterConfig& config = *found;

        nlohmann::json tools = nlohmann::json::object();
        for (size_t i = 0; i < nozzles.size(); ++i) {
            auto features               = config.tools.front().features;
            features["nozzle_diameter"] = Domain::Preset::FeatureValue{nozzles[i]};
            nlohmann::json tool{{"class", "FFF"}, {"features", features}};
            if (!colors[i].empty()) {
                tool["material_package_instance"]["package"]["material"] =
                    {{"type", "PLA"}, {"primary_color", {{"color_rgba", colors[i] + "ff"}}}};
            }
            tools[std::to_string(i)] = tool;
        }
        printer_list["printers"].push_back({
            {"uuid", UUID},
            {"name", "Connect printer"},
            {"model", config.model.model},
            {"base_model", config.model.base_model},
            {"tool_count", nozzles.size()},
            {"tools", tools},
        });
        project_interactor.connect_message_handler().handle_select_printer_message(
            nlohmann::json{{"uuid", UUID}}.dump()
        );
        REQUIRE(
            Tests::dispatch_until(
                main_thread_dispatcher,
                [this] { return printers().selected_uuid() == UUID; }
            )
        );
        REQUIRE(slot_count() == nozzles.size());
        undo().take_snapshot(UndoSnapshotType::SelectPrinterPreset);
    }

    nlohmann::json printer_list{{"printers", nlohmann::json::array()}};
    Strings warnings;
};

} // namespace

TEST_CASE_METHOD(
    ColorSyncFixture,
    "ColorSlicer: a sync moves everything that is printed with the colors",
    "[ModelColors][color_sync][ColorSlicer]"
)
{
    select_printer({0.4, 0.4, 0.4, 0.4}, {"#0000F0", "#00F000", "", "#F00000"});
    set_colors({"#FF0000", "#0000FF", "#00FF00", "#123456"});
    // Red, with blue infill and green from 5 mm on.
    ModelObject& cube = add_cube(0);
    cube.object_settings.overrides.set("infill_extruder", 2);
    Domain::VolumeSettings range;
    range.overrides.set("extruder", 3);
    cube.layer_config_ranges.emplace(Domain::LayerHeightRange{5., 10.}, range);
    set_layer_code(Domain::CustomGCode::Type::ToolChange, 2);
    const auto print_extruder = [this](const char* key)
    { return preset().print.config_box().items.opt(key).get<int>(); };
    REQUIRE(print_extruder("perimeter_extruder") == 1);

    REQUIRE(printers().sync_colors_with_printer());

    CHECK(extruder(cube) == 4);
    CHECK(cube.object_settings.overrides.get("infill_extruder")->get<int>() == 1);
    CHECK(cube.layer_config_ranges.begin()->second.overrides.get("extruder")->get<int>() == 2);
    CHECK(layer_extruder() == 1);
    CHECK(colors() == Strings{"#0000F0", "#00F000", "#00FF00", "#F00000"});
    CHECK(enabled() == Flags{true, true, false, true});
    // The print settings are the ones of the user.
    CHECK(print_extruder("perimeter_extruder") == 1);
}

TEST_CASE_METHOD(
    ColorSyncFixture,
    "ColorSlicer: a sync moves the color mixes and the extruder of the supports",
    "[ModelColors][color_sync][ColorSlicer]"
)
{
    select_printer({0.4, 0.4, 0.4, 0.4}, {"#0000F0", "#00F000", "#F00000", ""});
    set_colors({"#FF0000", "#0000FF", "#00FF00", "#123456"});
    ModelObject& cube                      = add_cube(0);
    Biz::Preset::PresetInteractor& presets = project_interactor.preset_interactor();
    presets.set_item_value(
        preset().print.config_box().items.opt("support_material_extruder"),
        Domain::ConfigValue{3}
    );
    Domain::VirtualExtruder mix;
    mix.id         = 5;
    mix.components = {{1, 0.5}, {2, 0.5}};
    REQUIRE(
        project_interactor.extruder_interactor()
            .set_virtual_extruders(
                project_interactor.selected_project_id(),
                project_interactor.selected_config_container_id(),
                {mix}
            )
            .has_value()
    );
    cube.volumes.front()->volume_settings.overrides.set("extruder", 5);

    REQUIRE(printers().sync_colors_with_printer());

    CHECK(extruder(*cube.volumes.front()) == 5);
    const auto& mixes = project_interactor.selected_config_container().virtual_extruders();
    REQUIRE(mixes.size() == 1);
    CHECK(
        mixes.front().components.at(0).extruder_id + mixes.front().components.at(1).extruder_id == 4
    );
    CHECK(preset().print.config_box().items.opt("support_material_extruder").get<int>() == 2);
}

TEST_CASE_METHOD(
    ColorSyncFixture,
    "ColorSlicer: undoing a sync brings back the colors, the painting and the extruders",
    "[ModelColors][color_sync][ColorSlicer]"
)
{
    select_printer({0.4, 0.4, 0.4, 0.4}, {"#0000F0", "", "", "#F00000"});
    set_colors({"#FF0000", "#0000FF", "#00FF00", "#123456"});
    paint(
        *add_cube(1).volumes.front(),
        {TriangleStateType::Extruder1, TriangleStateType::Extruder2}
    );
    undo().take_snapshot(UndoSnapshotType::MMPaintingStroke);
    const auto cube = [this]() -> const ModelObject& { return *model().objects.front(); };
    const Flags enabled_before = enabled();
    // They have no step of their own, they have to stay too.
    pick_color(2, "#00FFFF");
    set_layer_code(Domain::CustomGCode::Type::ToolChange, 2);
    const Strings before = colors();

    REQUIRE(printers().sync_colors_with_printer());
    const Strings after = colors();
    CHECK(after == Strings{"#0000F0", "#0000FF", "#00FFFF", "#F00000"});
    CHECK(extruder(cube()) == 4);
    CHECK(painting(*cube().volumes.front(), 1) == "4");
    CHECK(layer_extruder() == 1);
    CHECK(enabled() == Flags{true, false, false, true});

    go_back();
    CHECK(colors() == before);
    CHECK(extruder(cube()) == 1);
    CHECK(painting(*cube().volumes.front(), 1) == "8");
    CHECK(layer_extruder() == 2);
    CHECK(enabled() == enabled_before);

    go_forward();
    CHECK(colors() == after);
    CHECK(extruder(cube()) == 4);
    CHECK(layer_extruder() == 1);
}

TEST_CASE_METHOD(
    ColorSyncFixture,
    "ColorSlicer: a sync with nozzles that can not print together",
    "[ModelColors][color_sync][ColorSlicer]"
)
{
    // No print preset is for both 0.4 and 0.8. Enabling them at once closed the application.
    SECTION("the colors go to the most heads that can")
    {
        select_printer({0.8, 0.4, 0.4}, {"#0000F0", "#F00000", "#FFFFFF"});
        set_colors({"#FF0000", "#0000FF", "#00FF00"});
        const ModelObject& red  = add_cube(1);
        const ModelObject& blue = add_cube(2);

        REQUIRE(printers().sync_colors_with_printer());

        CHECK(extruder(red) == 2);
        CHECK(extruder(blue) != 1);
        CHECK(enabled() == Flags{false, true, true});
        CHECK(colors() == Strings{"#0000F0", "#F00000", "#FFFFFF"});
    }

    SECTION("another head is picked")
    {
        PickedExtruders dialogs;
        project_interactor.set_dialog_provider(&dialogs);
        select_printer({0.4, 0.8, 0.4}, {"#FF0000", "#0000F0", "#FFFFFF"});
        set_colors({"#FF0000", "#0000FF", "#00FF00"});
        const ModelObject& red  = add_cube(1);
        const ModelObject& blue = add_cube(2);
        warnings.clear();

        dialogs.extruders = std::nullopt;
        CHECK_FALSE(printers().sync_colors_with_printer());
        // Blue is loaded, but its head can not print with the other ones.
        REQUIRE(dialogs.rows.size() == 2);
        CHECK(dialogs.rows[0].matched);
        CHECK_FALSE(dialogs.rows[1].matched);
        CHECK(dialogs.rows[1].selection != 1);
        CHECK(extruder(blue) == 2);

        dialogs.extruders = std::vector<int>{0, 1};
        REQUIRE(printers().sync_colors_with_printer());
        CHECK(extruder(red) == 1);
        CHECK(extruder(blue) == 2);
        CHECK(enabled() == Flags{true, false, true});
        REQUIRE(warnings.size() == 1);
        CHECK(warnings.front().find(": 2.") != std::string::npos);
        project_interactor.set_dialog_provider(nullptr);
    }
}

TEST_CASE_METHOD(
    ColorSyncFixture,
    "ColorSlicer: a sync puts the filaments of the printer instead of the ones of the file",
    "[ModelColors][color_sync][ColorSlicer]"
)
{
    select_printer({0.4, 0.4, 0.4}, {"#0000F0", "", "#F00000"});
    // A file made with other settings for this printer.
    Biz::Preset::PresetInteractor& presets = project_interactor.preset_interactor();
    presets.set_preset_value(
        Domain::FDMConfigLocation::Print,
        0,
        "brim_width",
        [](auto& item) { item.set(3.5); }
    );
    for (const int slot : {0, 1, 2}) {
        presets.set_preset_value(
            Domain::FDMConfigLocation::Filament,
            slot,
            "filament_density",
            [](auto& item) { item.set(1.99); }
        );
    }
    REQUIRE(
        project_interactor.new_project_with_preset(preset().metadata(), preset().config()).has_value()
    );
    project_interactor.connect_message_handler().handle_select_printer_message(
        nlohmann::json{{"uuid", UUID}}.dump()
    );
    REQUIRE(
        Tests::dispatch_until(
            main_thread_dispatcher,
            [this] { return printers().selected_uuid() == UUID; }
        )
    );
    set_colors({"#FF0000", "#0000FF", "#00FF00"});
    add_cube(1);
    const auto origin = [this](size_t slot) { return preset().materials.at(slot).origin; };
    const auto density = [this](size_t slot)
    { return preset().materials.at(slot).config_box().items.opt("filament_density").get<double>(); };
    using Domain::Preset::PresetOrigin;
    // Picking the printer chose its filaments already, so the ones of the file are chosen again.
    const std::string file_material = preset().materials.at(1).id;
    presets.select_material_preset(0, file_material, true);
    presets.select_material_preset(2, file_material, true);
    REQUIRE(origin(0) == PresetOrigin::Runtime);
    REQUIRE(preset().print.origin == PresetOrigin::Runtime);

    PickedExtruders dialogs;
    project_interactor.set_dialog_provider(&dialogs);
    dialogs.extruders = std::nullopt;
    CHECK_FALSE(printers().sync_colors_with_printer());
    REQUIRE(dialogs.rows.size() == 1);
    // Cancelled: nothing changes.
    CHECK(origin(0) == PresetOrigin::Runtime);
    CHECK(origin(2) == PresetOrigin::Runtime);

    dialogs.extruders = std::vector<int>{2};
    REQUIRE(printers().sync_colors_with_printer());
    project_interactor.set_dialog_provider(nullptr);

    CHECK(origin(0) == PresetOrigin::System);
    CHECK(origin(1) == PresetOrigin::Runtime); // no filament in it
    CHECK(origin(2) == PresetOrigin::System);
    CHECK(density(0) != 1.99);
    CHECK(colors() == Strings{"#0000F0", "#0000FF", "#F00000"});
    // The print settings are the ones of the file, and its filament can be selected again.
    CHECK(preset().print.origin == PresetOrigin::Runtime);
    presets.select_material_preset(2, file_material, true);
    CHECK(density(2) == 1.99);
}
