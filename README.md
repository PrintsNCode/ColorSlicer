# ColorSlicer

A fork of [PrusaSlicer](https://github.com/prusa3d/PrusaSlicer) 3.0.0-beta1 that keeps **colors** and
**print settings** when you open a 3MF written by another application, and **colors** from OBJ files.

## Download

| Platform | Download | Install guide |
|---|---|---|
| **macOS** (Apple Silicon) | `.dmg` from the [Releases page](https://github.com/PrintsNCode/ColorSlicer/releases) | [macOS app and disk image](#macos-app-and-disk-image) below |
| **Windows** (64-bit) | `.zip` from the [Releases page](https://github.com/PrintsNCode/ColorSlicer/releases) | **[README-Windows.md](README-Windows.md)** (download, GitHub build, or build from a clean PC) |

What changed in each version: [CHANGELOG.md](CHANGELOG.md). The original PrusaSlicer README is in [README-PrusaSlicer.md](README-PrusaSlicer.md).

> ColorSlicer is an independent, unofficial project, **not affiliated with or endorsed by Prusa Research**.
> "Prusa" and "PrusaSlicer" are trademarks of Prusa Research a.s. This fork is licensed under the same
> **GNU AGPL-3.0** as PrusaSlicer. See [LICENSE](LICENSE).

## The problem

PrusaSlicer 3.0 opens 3MF files from Bambu Studio, OrcaSlicer, Anycubic Slicer Next, MakerWorld, Blender
or CAD tools as geometry only. Colors, the filament palette and the author's print settings are dropped
(see [`doc/3mf-import-matrix.md`](doc/3mf-import-matrix.md)). Related upstream issues:
[#4503](https://github.com/prusa3d/PrusaSlicer/issues/4503) (`basematerials` ignored),
[#12502](https://github.com/prusa3d/PrusaSlicer/issues/12502) (Bambu painting, fixed in 2.7.4),
[#14964](https://github.com/prusa3d/PrusaSlicer/issues/14964) (filament colors lost).

## What this fork does

When a 3MF **without PrusaSlicer's own project data** is opened:

1. **Colors are kept.** Every color becomes an extruder of the printer. If the file uses more than one color
   the new project starts on the printer variant with the most tool slots (for example *Prusa CORE One INDX*
   with 8 tools). If the file has more colors than extruders, the first colors the model uses get an extruder
   each and every other color is printed with the extruder of the nearest one.
2. **Print settings are imported apart.** The settings stored in the file are translated to PrusaSlicer options
   and kept apart: the PrusaSlicer presets stay as they are. **3MF settings** in the print settings lists the
   values of the file next to the preset in use; tick the ones you want and use them (they show up as
   **modified**, to save or revert), or restore your preset.

3. **Plates become beds.** Every plate of a BambuStudio / OrcaSlicer / Anycubic Slicer Next file
   (`<plate>` in `Metadata/model_settings.config`) becomes a bed of the printer, with its objects where they were
   on the plate. When they do not fit the bed of the selected printer, they are centered on it.

3MF files saved by PrusaSlicer are loaded as before.

This happens when the file is opened as a project (**File → Open project**, dragging a single 3MF into the window,
or the **Add / Import** button while the current project is empty).

### Files added to a project

Every model keeps its colors, whatever the project has already and wherever the file comes from: BambuStudio,
OrcaSlicer, CAD tools, OBJ, and projects saved by PrusaSlicer or ColorSlicer.

- A color goes to the extruder that already has the same one. The extruders that print something never change.
- Every other color gets an extruder that prints nothing, first the ones which are switched off. It is switched on,
  with the color of the file, whether that filament is loaded in the printer or not.
- When the free extruders are not enough, the model goes to a bed of its own printer group, with its colors and the
  same printer. A notification tells it. Later files use that group too when their colors fit.
- Undo removes the model, its printer group, and gives the extruders their colors back.
- Objects pasted from another project or from another printer group work the same way. Dragging an object to a bed of
  another printer group does not: it is printed with the extruders of that group.

Only a file with more colors than the printer has extruders shares some: every object of it gets its own ones, and the
colors left go to the nearest one. A 3MF or OBJ added as a part of an object stays in it, so there the nearest color is
used when no extruder is free. Print settings are not imported in these cases. The tool `import_models` of the MCP
server always adds files this way, also a single one to an empty project.

### Color sources understood

| Source in the 3MF | What is read |
|---|---|
| Core spec `basematerials` (`pid`, `pindex`, `p1`-`p3`) | Per-object and per-triangle colors |
| Materials extension `m:colorgroup` | Per-triangle colors |
| Bambu / Orca `paint_color` attribute | Per-triangle painting (filament states) |
| `Metadata/model_settings.config` | Extruder of every object and part |
| `Metadata/project_settings.config` → `filament_colour` | The filament palette |

The most used color of a volume becomes the extruder of that volume; triangles with another color are painted.

### OBJ files

OBJ files keep their colors too, from two sources:

| Source in the OBJ | What is read |
|---|---|
| Vertex colors `v x y z r g b` (Blender, MeshLab...) | A face takes the average of its vertices (0-1 or 0-255) |
| `mtllib` + `usemtl` | `Kd` of the material in the `.mtl` next to the OBJ |

Vertex colors win over materials. Colors are weighted by the area they cover. Up to 16 distinct colors are kept; OBJ files with continuous
colors (scans, gradients, per-vertex painting) are quantized to a small palette (k-means in Lab space), so a
dark model with a few bright details no longer ends up all black. The most used color becomes the extruder of the object and the other faces are painted.
Only OBJ files with two or more colors are treated as colored.

- In an **empty project with one extruder**, a colored OBJ starts a new project on the printer with the most
  tool slots (CORE One INDX), like a foreign 3MF.
- In any other project it is added like a 3MF, see [Files added to a project](#files-added-to-a-project).

### Print settings translated

Read from `Metadata/project_settings.config` (Bambu Studio / OrcaSlicer / Anycubic Slicer Next format).
Unknown keys, and values that are not valid for the target option, are skipped. Values are also written to
the tool presets that override the print preset (fill density and pattern, for example), so they are not
hidden by an override.

| Group | Foreign key → PrusaSlicer option |
|---|---|
| Layers | `layer_height`→`layer_height`, `initial_layer_print_height`→`first_layer_height` |
| Walls and shells | `wall_loops`→`perimeters`, `top_shell_layers`→`top_solid_layers`, `bottom_shell_layers`→`bottom_solid_layers`, `top_shell_thickness`→`top_solid_min_thickness`, `bottom_shell_thickness`→`bottom_solid_min_thickness`, `wall_generator`→`perimeter_generator`, `wall_sequence`→`external_perimeters_first`, `detect_thin_wall`→`thin_walls`, `ensure_vertical_shell_thickness`→`ensure_vertical_shell_thickness`, `spiral_mode`→`spiral_vase` |
| Seam | `seam_position`→`seam_position` (`back`→`rear`, `aligned_back`→`aligned`) |
| Infill and surfaces | `sparse_infill_density`→`fill_density`, `sparse_infill_pattern`→`fill_pattern`, `top_surface_pattern`→`top_fill_pattern`, `bottom_surface_pattern`→`bottom_fill_pattern`, `infill_direction`→`fill_angle`, `ironing_type`→`ironing` + `ironing_type`, `ironing_speed`, `ironing_spacing`, `ironing_flow`→`ironing_flowrate`, `infill_anchor`, `infill_anchor_max`, `infill_wall_overlap`→`infill_overlap`, `bridge_angle`, `thick_bridges`, `extra_perimeters_on_overhangs`, `minimum_sparse_infill_area`→`solid_infill_below_area` |
| Supports | `enable_support` + `support_type`→`support_material` (off / manual only / on), `support_style` / tree→`support_material_style`, `support_threshold_angle`→`support_material_threshold`, `support_top_z_distance`→`support_material_contact_distance`, `support_bottom_z_distance`→`support_material_bottom_contact_distance`, `support_interface_top_layers`→`support_material_interface_layers`, `support_base_pattern_spacing`→`support_material_spacing`, `support_object_xy_distance`→`support_material_xy_spacing`, `support_on_build_plate_only`→`support_material_buildplate_only`, `raft_layers`, `support_angle`→`support_material_angle`, `support_interface_spacing`→`support_material_interface_spacing`, `support_base_pattern`→`support_material_pattern`, `support_interface_pattern`→`support_material_interface_pattern`, `support_interface_bottom_layers`→`support_material_bottom_interface_layers`, `raft_contact_distance`, `raft_first_layer_expansion` |
| Skirt, brim, prime tower | `brim_type`→`brim_type`, `brim_width`→`brim_width`, `skirt_loops`→`skirts`, `skirt_distance`, `skirt_height`, `enable_prime_tower`→`wipe_tower`, `prime_tower_width`→`wipe_tower_width` |
| Speeds | `outer_wall_speed`→`external_perimeter_speed`, `inner_wall_speed`→`perimeter_speed`, `small_perimeter_speed`, `sparse_infill_speed`→`infill_speed`, `internal_solid_infill_speed`→`solid_infill_speed`, `top_surface_speed`→`top_solid_infill_speed`, `bridge_speed`, `gap_infill_speed`→`gap_fill_speed`, `initial_layer_speed`→`first_layer_speed`, `travel_speed`, `support_speed`→`support_material_speed` |
| Accelerations | `default_acceleration`, `outer_wall_acceleration`→`external_perimeter_acceleration`, `inner_wall_acceleration`→`perimeter_acceleration`, `sparse_infill_acceleration`→`infill_acceleration`, `top_surface_acceleration`→`top_solid_infill_acceleration`, `initial_layer_acceleration`→`first_layer_acceleration`, `bridge_acceleration`, `travel_acceleration` |
| Line widths | `line_width`→`extrusion_width`, and the per-feature widths (`outer_wall_line_width`, `inner_wall_line_width`, `sparse_infill_line_width`, `internal_solid_infill_line_width`, `top_surface_line_width`, `initial_layer_line_width`, `support_line_width`) |
| Precision | `resolution`, `xy_contour_compensation`→`xy_size_compensation`, `bridge_flow`→`bridge_flow_ratio`, `fuzzy_skin`, `fuzzy_skin_thickness`, `elefant_foot_compensation`, `slice_closing_radius`, `reduce_crossing_wall`→`avoid_crossing_perimeters`, `print_sequence`→`complete_objects` |

Approximations: Orca `auto_brim`/`brim_ears` → `outer_only`; `ensure_moderate` and `ensure_critical_only` →
`partial`; `zig-zag` → `rectilinear`; `tri-hexagon` → `stars`; `monotonicline` → `monotoniclines`.
Speeds and accelerations come from another machine, so review them before printing.

**Not imported:** filament settings (temperatures, fans, flow), printer settings (retraction, machine limits,
G-code), per-object overrides. Print settings are imported for FFF printers only.

## How it works

```
3MF ──► load_3mf ──► Loaded3MF.file_colors / file_colors_used / file_print_settings
                 └─► Project.imported_colors() / imported_print_settings()   (transient, never saved)
                 └─► ProjectInteractor:
                       1. pick the printer (INDX variant with most slots when > 1 color is used)
                       2. FileLoadingLogic::apply_imported_colors()   → extruder_colour + model remap
                       3. Project::file_print_settings()              → 3MF settings dialog (ForeignPrint::apply_to_box)
```

Colors cannot be mapped to extruders while loading, because only the project knows its printer. So the
loader collects one palette per file (color *i* is painting state *i + 1* and extruder *i + 1* of the loaded
model) and the importer maps the palette to the real extruders afterwards.

### Code map (paths under `src/`)

| File | Role |
|---|---|
| `slic3r-shared/.../Format/3mf/ColorImport.{hpp,cpp}` | Dependency-free helpers: color parsing, palette building, nearest color, extruder planning |
| `slic3r-shared/.../Format/3mf/ForeignConfig.{hpp,cpp}` | Reads Bambu/Orca filament colors and extruder per object / part |
| `slic3r-shared/.../Format/3mf/Model3mf.{hpp,cpp}` | Parses `basematerials`, `colorgroup` and `paint_color` |
| `slic3r-shared/.../Format/3mf.cpp` | Turns colors into extruders and painting; collects the used colors and settings |
| `slic3r-shared/.../Format/3mf/ForeignPrint.{hpp,cpp}` | JSON parsing and the translation table |
| `slic3r-shared/.../Format/3mf/ForeignPrintApply.cpp` | Writes translated values into the print preset |
| `slic3r-shared/.../Format/ObjColors.{hpp,cpp}`, `OBJ.cpp`, `objparser.cpp` | OBJ vertex colors, `.mtl` reading, per-face palette |
| `slic3r-shared/.../FileLoadingLogic.{hpp,cpp}` | `apply_imported_colors`, `remap_model_extruders` |
| `slic3r-shared/.../ModelColors.{hpp,cpp}` | Extruders the model prints with, moving it to other ones, extruders and printer groups for the files added to a project |
| `slic3r-shared/.../ProjectFileColors.{hpp,cpp}` | Colors of the objects of a PrusaSlicer project which are added to another one |
| `slic3r-shared/.../App/Undo/PrinterGroupHistory.{hpp,cpp}` | Colors of the extruders, and tool changes and pauses of the layer slider, that undo brings back |
| `slic3r-shared/.../ProjectInteractor.cpp` | Applies colors and settings to a freshly loaded project |
| `slic3r-shared/.../Preset/PresetInteractor.{hpp,cpp}` | Selects the printer variant with the most tool slots |
| `slic3r-domain/.../Project.{hpp,cpp}` | `ImportedColors`, `imported_colors()`, `imported_print_settings()` |

To translate another option, add one line to `translate()` in `ForeignPrint.cpp`
(`m.direct("their_key", "prusa_key")`, or `m.mapped(...)` with a value table) and a test case.

## Prusa Connect printers: colors of the loaded filaments

With a printer from Prusa Connect (tested on *CORE One INDX*, 8 tools), colors are synced **only when you ask**:
the **sync button** (two arrows) next to the cog of the printer preset, or **Configuration → Sync colors from
printer**. Opening a 3MF, picking a printer or changing a filament never changes the colors of the project.

When you sync:

- **The printer is found.** The selected Connect printer, otherwise the first online Connect printer of the same
  model is selected.
- **Loaded filaments go to their heads.** Any material is read (PLA, PETG-CF, PVA...):
  `material.primary_color.color_rgba` and, if missing, any color field of the head's material package. Heads with
  no reported color keep theirs. If the printer reports no color at all, nothing changes.
- **Model colors go to the most similar loaded filament** (CIE Lab, delta E ≤ 35, every filament takes one color).
- **You check every color in one window.** Two columns: each color of the model (swatch and name) and the
  extruder that will print it (swatch, name, *loaded* or *empty*). Colors without a matching filament are marked
  in orange and start on the closest loaded one. Pick another extruder in any row; an empty extruder takes that
  color and you are told to load it. Cancel leaves everything as it was.
- **Filament presets follow the printer too.** Every head with a filament gets the preset of its type (Prusament,
  otherwise Generic). The filament settings a 3MF came with stay in the **From 3MF** filter of the filament profiles.
- **Extruders follow the printer.** Extruders with a filament are switched on and empty ones nothing prints with
  are switched off, also with an empty project. PrusaSlicer has no print profile for very different nozzles at once
  (0.4 and 0.8): colors are proposed only for the heads that can print together, the other ones stay off.
- **Everything printed with a color moves with it:** objects, parts and modifiers, multi-material painting, height
  ranges, tool changes of the layer slider, the extruders chosen for infill or supports, and color mixes. Each
  printer group is synced on its own; the other groups keep their colors.
- **Ctrl+Z undoes a sync** with the colors of the extruders, the painting, the tool changes of the layer slider and
  the extruders switched on. A color picked by hand is never undone together with another action.

**Plates with different colors.** A BambuStudio / OrcaSlicer file whose plates print with different colors gets
one printer group per set of colors (plates with the same colors share one). Every group has its own 8 extruder
colors, so no plate loses a color to another one, and syncing the group of one bed leaves the other beds as they
were.

Code: `PhysicalPrinterInteractor::sync_colors_with_printer`, `ProjectInteractor::fit_model_to_extruder_colors` /
`apply_extruder_mapping`, `ModelColors::move_to_extruders`, `ColorImport::plan_slots`,
`PrinterPresetSelector::connect_material_colors`, `IMessageDialogProvider::show_color_mapping_dialog`
(`WX/ColorMappingDialog`), `FileLoadingLogic::plate_color_groups` / `apply_imported_colors_by_group`.

### Other interface changes
- **Discard all** in the unsaved-changes dialog.
- **Undo keeps the layer slider.** In PrusaSlicer 3.0.0-beta1, undoing any action removes the tool changes, pauses and
  G-codes of the layers.
- **Delete user print presets** with the trash button next to the print preset (same removal as the *Remove preset* button of the print settings).
- Collapsible **Extruder print presets** list, and collapsible **Filaments** list.
- **Keep all** next to *Discard all*; tools with the same settings are saved as one tool print preset.
- Objects on no bed are put on the first bed when a file is opened, objects larger than the bed are scaled
  down after asking (1000 times for files in meters); **Move to bed...** and **Scale to print volume** in the
  object menu.
- **3MF settings** (print settings dialog): print settings of the opened 3MF next to the preset in use, to
  use the ticked ones or restore the preset; **Compare presets** copies ticked values to your presets.
- Your presets live in the data folder (`~/Library/Application Support/PrusaSlicer3-dev` on macOS,
  `%APPDATA%\PrusaSlicer3-dev` on Windows), shared with PrusaSlicer 3 beta; updating ColorSlicer never
  touches it.
- Filament profiles: **Mine** filter (your saved filament presets), trash button on them, and **Apply to all PLA**
  (or the type of the selected filament) to put it on every extruder with the same filament type.
- **From 3MF** filter, only for a file with its own filament settings. The presets of a project, shown as
  "(From 3mf)", are listed next to the installed ones; in PrusaSlicer 3.0.0-beta1 nothing else can be selected below
  them (`Biz/Preset/KeptPresets`).
- Complete Spanish translation (`resources/localization/es`).

## New version notice

ColorSlicer tells its users about a new ColorSlicer release (Preferences → *Notify about new versions*, on by
default): it reads the latest release of this repository from the GitHub API, compares its tag with
`COLORSLICER_VERSION` and shows *ColorSlicer X is available* with a button to the Releases page. New versions of
PrusaSlicer itself arrive inside ColorSlicer releases. Profile updates of Prusa (printers, filaments, colors) are
not affected: they keep coming from Prusa as before.

**Version numbers.** People see *<PrusaSlicer beta>.<release>*: `3.0.0-beta1-colorslicer.3` is shown as
**ColorSlicer 1.03** (window title, new version notice, Release name), the first release on beta2 is 2.01. The tag
keeps the full form because the notice compares versions with semver, where it sorts correctly.

**Releasing a version:** set `COLORSLICER_VERSION` in [`colorslicer-version.inc`](colorslicer-version.inc), commit,
then push the tag `v` + that version. The Windows workflow refuses a tag that does not match.

## Building

Follow [`doc/Build.md`](doc/Build.md) (build the dependencies first), configuring with
`-DSLIC3R_BUILD_TESTS=ON`. Tested on macOS 27 (Apple Silicon) with Xcode 27.2 and CMake 3.27
(CMake 4.x fails on this tree).

```bash
cmake -S deps -B deps/build -DCMAKE_OSX_SYSROOT="$(xcrun --show-sdk-path)" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0
cmake --build deps/build -j4
cmake -S . -B build -DCMAKE_PREFIX_PATH="$PWD/deps/build/destdir/usr/local" \
  -DCMAKE_OSX_SYSROOT="$(xcrun --show-sdk-path)" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 -DSLIC3R_BUILD_TESTS=ON
cmake --build build -j4
./build/src/slic3r-app-launcher/slic3r-app-launcher --datadir ~/colorslicer-data
```

`--datadir` keeps the test configuration apart from an existing PrusaSlicer installation.

**After an Xcode update** the build folders keep the path of the old SDK (`MacOSX27.0.sdk/usr/include`
"non-existent path"). Keep `deps/build/downloads`, delete the rest of `deps/build` and `build`, and run the
commands above again.

**Windows:** step by step from a PC with nothing installed in [README-Windows.md](README-Windows.md); the
workflow [`colorslicer_windows.yml`](.github/workflows/colorslicer_windows.yml) builds the portable .zip on GitHub.

### macOS app and disk image

PrusaSlicer 3.0 alpha does not ship macOS packaging. [`make-macos-app.sh`](make-macos-app.sh) builds
`dist/ColorSlicer.app` and `dist/ColorSlicer.dmg` from an existing build: it creates the bundle, copies the
non-system dynamic libraries and rewrites their paths, signs ad-hoc and creates the image.

```bash
./make-macos-app.sh . ColorSlicer
```

The build is **not notarized**. On first launch use right click → Open, or
`xattr -dr com.apple.quarantine /Applications/ColorSlicer.app`. The image is for the architecture it was built on.

## Tests

```bash
./build/src/slic3r-shared/slic3r-shared-tests "[ColorSlicer],[colors],[colorimport],[foreignprint],[objcolors]"
```

| Tag | Covers |
|---|---|
| `[colorimport]` | Color parsing, painting-state encoding, palette reduction, extruder planning |
| `[colors]` | 3MF fixtures in `test/data/test_3mf/color_*.3mf` (basematerials, colorgroup, Bambu, per-part colors, plates), extruder remapping |
| `[objcolors]` | OBJ vertex colors, `.mtl` materials, 0-255 colors, files without colors (`test/data/test_obj/`) |
| `[foreignprint]` | JSON parsing, translation tables, applying values to a real print config box |
| `[ModelColors]` | Files added to a project, syncing with a simulated Connect printer, undoing both |
| `[undo]` | Which colors and tool changes undo brings back |
| `[ColorSlicer]` | Everything else of ColorSlicer: beds, arranging, saving presets |

Manually verified: a 10-filament, 2-plate 3MF from Anycubic Slicer Next on a *Prusa CORE One INDX* (8 tools):
colors on both plates, settings highlighted as modified.

## Known limitations

- OBJ textures (`map_Kd` images) are not supported, only flat colors (see OBJ section).
- `paint_color` from Bambu/Orca is read as-is; files from Bambu Studio versions that changed the format may need adjusting.
- Import of print settings is FFF only.
- At most as many distinct colors as the printer has extruders; the rest are merged into the nearest one.
- A 3MF with several volumes added as a part becomes one part without colors (PrusaSlicer merges the volumes).

## Upstream

The color part is proposed to PrusaSlicer as two small, separate changes: the colors of 3MF files in
[#16581](https://github.com/prusa3d/PrusaSlicer/pull/16581), and then syncing with the printer. ColorSlicer already
has both, and more. This fork is where the settings translation lives. Related tools that solve the color part
outside the slicer, by converting the file first:
Panda2Prusa, PaintPort, BedReady. ColorSlicer does it inside the slicer, without a conversion step.

## Credits and license

Based on [PrusaSlicer](https://github.com/prusa3d/PrusaSlicer) by Prusa Research, which is based on
Slic3r by Alessandro Ranellucci and the RepRap community. Changes by Carlos ([@PrintsNCode](https://github.com/PrintsNCode)). Licensed under the **GNU Affero General Public License v3.0**; the source of any distributed
binary must be made available. See [LICENSE](LICENSE).
