# ColorSlicer version, kept apart from version.inc so the merges of PrusaSlicer do not touch it.
# Change it before every release: the tag must be "v" + this value (the Windows workflow checks it).
# The running app compares it with the newest release on GitHub to tell the user about a new version.
# Format: <PrusaSlicer version>-colorslicer.<n>, for example 3.0.0-beta1-colorslicer.2.
# For a final PrusaSlicer version use <version>-stable-colorslicer.<n> (3.0.0-stable-colorslicer.1),
# so it sorts after its alpha, beta and rc versions.
set(COLORSLICER_VERSION "3.0.0-beta1-colorslicer.3")
# Number after "colorslicer." (2 for 3.0.0-beta1-colorslicer.2), shown in the window title next to the
# PrusaSlicer version: "PrusaSlicer 3.0.0-beta1 + ColorSlicer.2".
string(REGEX REPLACE "^.*colorslicer\\.([0-9]+)$" "\\1" COLORSLICER_NUMBER "${COLORSLICER_VERSION}")
