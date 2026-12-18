# ColorSlicer version, kept apart from version.inc so the merges of PrusaSlicer do not touch it.
# Change it before every release: the tag must be "v" + this value (the Windows workflow checks it).
# The running app compares it with the newest release on GitHub to tell the user about a new version.
# Format: <PrusaSlicer version>-colorslicer.<n>, for example 3.0.0-beta1-colorslicer.2.
# For a final PrusaSlicer version use <version>-stable-colorslicer.<n> (3.0.0-stable-colorslicer.1),
# so it sorts after its alpha, beta and rc versions.
set(COLORSLICER_VERSION "3.0.0-beta1-colorslicer.4")
# Number after "colorslicer." (3 for 3.0.0-beta1-colorslicer.3).
string(REGEX REPLACE "^.*colorslicer\\.([0-9]+)$" "\\1" COLORSLICER_NUMBER "${COLORSLICER_VERSION}")
# What people see: <number of the PrusaSlicer alpha/beta/rc>.<two digits of COLORSLICER_NUMBER>,
# "1.03" for 3.0.0-beta1-colorslicer.3. The tag keeps the full version, which sorts correctly.
set(COLORSLICER_STAGE "")
if (COLORSLICER_VERSION MATCHES "^[0-9.]+-[a-z]+([0-9]+)-colorslicer\\.[0-9]+$")
    set(COLORSLICER_STAGE "${CMAKE_MATCH_1}")
elseif (COLORSLICER_VERSION MATCHES "^([0-9]+)\\.")
    set(COLORSLICER_STAGE "${CMAKE_MATCH_1}")
endif()
if (COLORSLICER_NUMBER LESS 10)
    set(COLORSLICER_DISPLAY "${COLORSLICER_STAGE}.0${COLORSLICER_NUMBER}")
else()
    set(COLORSLICER_DISPLAY "${COLORSLICER_STAGE}.${COLORSLICER_NUMBER}")
endif()
