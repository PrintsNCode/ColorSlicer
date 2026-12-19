# ColorSlicer changelog

Release notes of each version are in [`doc/releases/`](doc/releases/). Pushing a tag `v*-colorslicer*` builds
Windows on GitHub and publishes the Release with the notes of `doc/releases/<tag>.md`.

## ColorSlicer 1.05 — v3.0.0-beta1-colorslicer.5 (unreleased)
- Saving a preset no longer asks, step by step, about the modifications which were not saved (one step per
  tool): they are kept and stay shown as modified.
- Saving the print preset saves the modified tool print presets too, under its name (only the print preset is
  ticked in the save dialog): most print values (supports, infill, perimeters...) are per tool, so before they
  were lost and the preset stayed modified. The print preset remembers them, and selecting it again brings them
  back.
- Arrange (D): an object which fits no free place (large, near the size of the bed with the spacing, brim
  and wipe tower, or partly off the bed) is centered on the bed it overlaps most instead of staying where it
  was.

[Notes](doc/releases/v3.0.0-beta1-colorslicer.5.md)

## ColorSlicer 1.04 — v3.0.0-beta1-colorslicer.4 (2026-12-18)
- Opening a 3MF with a damaged or cut short painting (seen in a Snapmaker slicer file) closed the app: cut short
  paintings are completed, damaged ones left unpainted, and the file opens.
- Print settings of a 3MF become the user print preset **3MF · <file name>**, selected after opening the file:
  the PrusaSlicer preset is kept as it is, so *Compare presets* shows the differences and copies values.
  Opening the same file again overwrites it; the trash button removes it. **3MF settings** lists every setting
  of the file too.
- Plates larger than the bed: the objects which fit keep their place; the others go to a new bed together,
  keeping their places relative to each other.
- Objects which fit no bed: a file whose objects are all off the beds (exported from Blender, far from the
  origin) gets them on the first bed; an object larger than the bed is scaled down after asking, 1000 times
  when it looks saved in meters ("Mr Burns" read as 79 m high).
- Object menu: **Move to bed...** (asks for the bed, also between printer groups) and **Scale to print
  volume** (was not implemented in PrusaSlicer 3).
- Scale field: a scale below 1 % (0.1 % for a model 1000 times too large) was ignored and the field went
  back to the old value (PrusaSlicer 3.0.0-beta1 bug).
- 3MF files with several plates: an object which ends off its bed (the plate of the other slicer is larger
  than the bed, or the object is on no plate) goes back on the bed of its plate, or on the first bed;
  arranging adds beds when they do not fit. Nothing is left far away any more.
- **3MF settings** button in the print settings: the print settings of the opened 3MF next to the preset in
  use (also after switching presets), to use the ticked ones or restore the preset (experimental).
- **Compare presets**: choose the left or right preset and *Copy all* or *Copy ticked* (with *Tick all* /
  *Untick all*) into the presets in use: tool values go to every tool, the dialog lists what was copied;
  printer settings are never copied.
- The print preset in the sidebar is colored when it or any tool print preset has modifications.
- Opening a 3MF no longer asks to keep or discard the changes of the tool presets: they are kept and shown as
  modified.
- The error about a setting using a switched off extruder has *Don't show again* (Preferences shows it
  again); "Colors synced with the printer" goes away after 8 s.
- User presets: ColorSlicer keeps using the same data folder (`PrusaSlicer3-dev`) when PrusaSlicer moves to
  a release candidate or a final version, so updating never hides your presets.

[Notes](doc/releases/v3.0.0-beta1-colorslicer.4.md)

## ColorSlicer 1.03 — v3.0.0-beta1-colorslicer.3 (2026-12-17)
Versions now read <PrusaSlicer beta>.<release> (1.03, then 2.01 on beta2).
Tools with the same settings are saved as one tool print preset (unticked identical tools follow the saved one);
*Keep all* in the unsaved changes dialog; the save dialog ticks only the main preset; Spanish *Guardar ajuste*.
Filaments: removing a preset no longer closes the app, *Mine* filter and trash button for your presets,
*Apply to all PLA* (same filament type only), foldable *Filaments* list in the sidebar.
[Notes](doc/releases/v3.0.0-beta1-colorslicer.3.md)

## v3.0.0-beta1-colorslicer.2 (2026-12-17)
Sync button next to the printer preset cog; colors sync only on demand (opening a 3MF keeps its colors); a dialog
shows every model color next to the extruder that prints it, with swatches, to check and change; syncing
switches on the extruders with a filament and puts the loaded material and color on every head; plates with different colors get their own printer groups. New version notice for ColorSlicer
releases (GitHub) instead of PrusaSlicer ones; own version number in `colorslicer-version.inc`;
window title "PrusaSlicer 3.0.0-beta1 + ColorSlicer.2".
[Notes](doc/releases/v3.0.0-beta1-colorslicer.2.md)

## v3.0.0-beta1-colorslicer.1 (2026-12-16)
Update to PrusaSlicer 3.0.0-beta1 keeping every ColorSlicer feature. Plates of BambuStudio / OrcaSlicer /
Anycubic Slicer Next files become beds with their objects. The print preset trash button uses
PrusaSlicer's new preset removal; heads that get a color are enabled; Spanish translation of the new texts.
[Notes](doc/releases/v3.0.0-beta1-colorslicer.1.md)

## v3.0.0-alpha15-colorslicer.2 (2026-12-12)
Based on PrusaSlicer 3.0.0-alpha15. Head colors synced from Prusa Connect for any material, model colors
rearranged to the loaded filaments without losing painting (per printer group), question only when colors
do not fit, *Discard all* in the unsaved-changes dialog, delete user print presets, collapsible extruder
print presets list, complete Spanish translation. [Notes](doc/releases/v3.0.0-alpha15-colorslicer.2.md)

## v3.0.0-alpha15-colorslicer.1
Update to PrusaSlicer 3.0.0-alpha15 keeping every ColorSlicer feature. macOS .dmg and Windows .zip.

## v3.0.0-alpha14-colorslicer.1
Update to PrusaSlicer 3.0.0-alpha14. Colors and print settings from foreign 3MF files (Bambu Studio, OrcaSlicer,
Anycubic Slicer Next, MakerWorld), colors from OBJ files, Windows build on GitHub Actions.

## v3.0.0-alpha12-colorslicer.2
First Windows build (portable .zip) next to the macOS .dmg.

## v3.0.0-alpha12-colorslicer.1
First ColorSlicer release (macOS, Apple Silicon): colors and print settings kept from foreign 3MF files.
