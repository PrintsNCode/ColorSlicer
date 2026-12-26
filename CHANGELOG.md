# ColorSlicer changelog

Release notes of each version are in [`doc/releases/`](doc/releases/). Pushing a tag `v*-colorslicer*` builds
Windows on GitHub and publishes the Release with the notes of `doc/releases/<tag>.md`.

## ColorSlicer 1.06 — v3.0.0-beta1-colorslicer.6 (2026-12-26)
- A model added to a project always keeps its colors. Before, they went to the nearest color of the project, also of
  an extruder which was off, and the ones of a 3MF saved by PrusaSlicer or ColorSlicer were not read at all: its
  model got the colors that the extruders with the same numbers had there. Now a color takes an extruder which prints
  nothing.
- When the free extruders are not enough, the model goes to a bed of its own printer group, with its colors and the
  same printer. Objects of a file with more colors than extruders are shared out the same way.
- The same for several files added at once, for files with a single color, and for a file added as a part of an object
  (its painting had the extruder numbers of the file). Filaments the file declares but does not use take no extruder.
- Objects copied from another project, or from another printer group, keep their colors when they are pasted.
- A 3MF of BambuStudio or OrcaSlicer with one filament keeps its color too, also when it is opened.
- A 3MF with an invalid UUID could not be opened ("Invalid UUID string").
- Ctrl+Z after *Sync colors from printer*, or after adding a file, brings back the colors of the extruders too. Undo
  also recovers them after switching to a printer with fewer extruders or deleting a printer group.
- Undoing any action removed the tool changes, pauses and G-codes of the layer slider without a word (PrusaSlicer
  3.0.0-beta1 bug). Now they stay, and undoing a sync or *Edit extruders* brings back their extruders.
- *Sync colors from printer* moves everything printed with a color: also height ranges, modifiers, tool changes of the
  layer slider, the extruders chosen for infill or supports, and color mixes.
- *Sync colors from printer* closed the app with filaments in heads whose nozzles cannot print together (0.4 and 0.8).
  Now colors are proposed only for the heads that can, and the notification names an extruder which is left off.
- Projects with their own presets, shown as "(From 3mf)": nothing else could be selected below them. The list of
  filaments had only the one of the file (empty with the *PLA* filter), and the same for the print presets of the
  tools, also for the ones of the printer after *Sync colors from printer*. Now the presets of PrusaSlicer and yours
  are listed next to the ones of the file (PrusaSlicer 3.0.0-beta1 bug).
- *Sync colors from printer* puts the filament presets of the printer (Prusament PLA for a head with PLA) instead of
  keeping the ones of the file, and cancelling its window leaves the filaments as they were too.
- Filament profiles: **From 3MF** filter, shown only when the opened file has its own filament settings. They can be
  selected again at any time, on any extruder with the same nozzle. Changing the printer preset or the print
  preset, or picking the same printer in the list, no longer drops the settings of the file.
- A preset of a 3MF which is the same as the installed one is no longer listed as "(From 3mf)".
- Command line with a printer profile: a 3MF of another slicer that uses extruders the printer does not have is
  printed with the first ones, or with the only one, instead of failing.
- Arrange (D) on a full bed: the objects without a free place were piled up in its center, on top of the other ones and
  without a word (since 1.05). They stay where they are and the app tells which ones; an object is centered only when
  it touches no other one.
- MCP server: *import_models* with one 3MF and an empty project opened the file as a project, with its printer and
  settings, and answered that nothing was added. It adds the models again, with their colors.
- Saving the print settings of one tool selected them in the other tools too, also when nothing was modified in them.

[Notes](doc/releases/v3.0.0-beta1-colorslicer.6.md)

## ColorSlicer 1.05 — v3.0.0-beta1-colorslicer.5 (2026-12-19)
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
