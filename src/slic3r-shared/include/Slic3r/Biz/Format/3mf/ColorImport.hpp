#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

/**
 * Helpers used when a 3MF written by another application (Blender, Bambu Studio, OrcaSlicer,
 * CAD tools, ...) carries colors and PrusaSlicer has to map them onto its extruders.
 *
 * Everything in here is plain C++ without any dependency on the rest of the application, so it
 * can be unit tested in isolation.
 */
namespace Slic3r::Biz::Format::ColorImport {

struct Rgba
{
    std::uint8_t r{0};
    std::uint8_t g{0};
    std::uint8_t b{0};
    std::uint8_t a{255};

    bool operator==(const Rgba&) const = default;
};

/**
 * Parses "#RRGGBB", "#RRGGBBAA", "RRGGBB" or "RRGGBBAA" (case-insensitive).
 * Alpha defaults to 255. Returns nullopt for anything else.
 */
std::optional<Rgba> parse_color(std::string_view text);

/** Formats as "#RRGGBB" (upper case). Alpha is dropped: it has no meaning for printing. */
std::string to_hex(const Rgba& color);

/**
 * Serializes the state of a whole (not split) triangle in the format understood by
 * FacetsAnnotation::set_triangle_from_string(), which is also what BambuStudio and OrcaSlicer
 * write into the `paint_color` attribute.
 *
 * State 0 (not painted) gives an empty string, 1 and 2 give "4" and "8", 3..16 give "0C".."DC",
 * 17..254 use the extended form.
 *
 * @param state Triangle state (extruder number, 1-based).
 */
std::string encode_leaf_state(unsigned state);

/** Largest state encode_leaf_state() can represent. */
inline constexpr unsigned MAX_TRIANGLE_STATE = 254;

/** Squared perceptual-ish distance ("redmean" approximation) between two colors. */
double distance_sq(const Rgba& a, const Rgba& b);

/** Index of the candidate closest to color. candidates must not be empty. */
std::size_t nearest_index(const Rgba& color, const std::vector<Rgba>& candidates);

struct PaletteResult
{
    /// Colors ordered by usage, most used first. Triangle state / extruder number is index + 1.
    std::vector<Rgba> colors;
    /// For every color id given out by PaletteBuilder::add(): its 1-based state.
    /// Colors that did not make it into the palette point to their nearest palette color.
    std::vector<unsigned> state_of_input;
};

/**
 * Collects the colors found in a file together with how much surface uses each of them, then
 * reduces them to at most as many colors as the printer has extruders.
 */
class PaletteBuilder
{
public:
    /**
     * Registers a color. Colors with equal RGB share one id (alpha is ignored).
     *
     * @param weight How much this use of the color counts (e.g. triangle area).
     * @return Id of the color, valid as index into PaletteResult::state_of_input.
     */
    std::size_t add(const Rgba& color, double weight = 1.0);

    std::size_t size() const { return m_entries.size(); }
    const Rgba& color(std::size_t id) const { return m_entries[id].color; }

    /**
     * Reduces the colors to at most max_colors. max_colors is clamped to [1, MAX_TRIANGLE_STATE].
     *
     * - Up to QUANTIZE_FACTOR * max_colors different colors (flat colors of a CAD or Blender model):
     *   keeps the max_colors most used colors, merging every other one into its nearest kept color.
     *   Colors ordered by usage, most used first.
     * - More than that (continuous colors of a scan, a photogrammetry or an AI generated model): a
     *   weighted k-means in the CIE Lab color space finds max_colors representative colors, so that
     *   a few small but very different regions are not lost behind the most used shades. They are
     *   ordered so that every prefix of the list is a good palette: the most used color first, then
     *   each time the color that is both used and far from the ones already chosen.
     */
    PaletteResult build(std::size_t max_colors) const;

    /// build() quantizes when there are more than QUANTIZE_FACTOR * max_colors different colors.
    static constexpr std::size_t QUANTIZE_FACTOR = 2;

private:
    struct Entry
    {
        Rgba color;
        double weight{0.};
    };

    std::vector<Entry> m_entries;
    // RGB packed as 0xRRGGBB -> index into m_entries.
    std::unordered_map<std::uint32_t, std::size_t> m_index_by_rgb;
};

/**
 * For every color of source returns the 1-based index of the nearest color of target.
 * Returns zeros when target is empty.
 */
std::vector<unsigned> map_to_nearest(const std::vector<Rgba>& source, const std::vector<Rgba>& target);

struct ExtruderPlan
{
    /// Color of extruder j + 1. At most slot_count items.
    std::vector<Rgba> extruder_colors;
    /// For every color of the file: the extruder (1-based) that prints it.
    /// All zeros when the file uses no color at all.
    std::vector<unsigned> extruder_of_file_color;
};

/**
 * Decides which extruder prints each color of a file.
 *
 * The first slot_count colors that the geometry really uses (in the order of the file) get an
 * extruder of their own. Every other color is printed with the extruder of the nearest one.
 *
 * @param file_colors Colors of the file. Color i is state i + 1 of the painting in the loaded model.
 * @param used        Which of the colors the geometry uses. Colors past its end count as used.
 * @param slot_count  How many extruders the printer has.
 */
ExtruderPlan plan_extruders(
    const std::vector<Rgba>& file_colors, const std::vector<bool>& used, std::size_t slot_count
);

/// plan_added_colors(): colors up to this distance (CIE76 delta E) print with the same extruder. Two shades
/// of the same filament color stay well below it.
inline constexpr double SUBSTITUTE_DELTA_E = 20.;

/// plan_slots(): a color of the model goes to a loaded filament up to this distance (CIE76 delta E),
/// so two clearly different shades of one color (a dark red model, a bright red spool) still pair,
/// while neighbouring colors (orange and red, about 40) do not.
inline constexpr double MATCH_DELTA_E = 35.;

struct AddedColorsPlan
{
    /// For every color of the file: the extruder (1-based) that prints it, 0 = none.
    std::vector<unsigned> extruder_of_file_color;
    /// Free extruders (0-based) that got a color of the file.
    std::vector<std::pair<std::size_t, Rgba>> taken;
};

/**
 * ColorSlicer: decides which extruder prints each color of a file added to a project that already
 * prints with other colors.
 *
 * - A color goes to the extruder that prints a similar one (delta E <= SUBSTITUTE_DELTA_E). The colors of
 *   one file never share an extruder this way: two blues stay apart while there is room.
 * - Every other color gets a free extruder, in the order of the file.
 * - Without a free extruder it goes to the nearest color.
 *
 * A color the geometry does not use gets no extruder.
 *
 * @param used           Which of the colors the geometry uses. Colors past its end count as used.
 * @param extruders      Color of every extruder in use, nullopt for the other ones.
 * @param free_extruders Extruders (0-based) that may get a new color, in the order they are taken.
 * @param only_similar   A color without a similar one gets no extruder either: its model is printed like
 *                       one without colors. For a file with one color, CAD tools always write one.
 */
AddedColorsPlan plan_added_colors(
    const std::vector<Rgba>& file_colors,
    const std::vector<bool>& used,
    const std::vector<std::optional<Rgba>>& extruders,
    const std::vector<std::size_t>& free_extruders,
    bool only_similar = false
);

struct SlotPlan
{
    /// For every current slot: the slot (1-based) that prints it from now on.
    std::vector<unsigned> new_slot_of_old;
    /// Color of every slot after the plan.
    std::vector<Rgba> slot_colors;
    /// Slots (0-based) without a known filament that received a color moved there: load that filament.
    std::vector<std::size_t> to_load;
    /// Current slots (0-based) whose color found neither a matching filament nor a free slot: they
    /// print with the nearest slot color from now on.
    std::vector<std::size_t> merged;
};

/**
 * ColorSlicer: arranges the colors a model uses over the slots of a printer of which only some
 * report the filament they hold.
 *
 * - Slots with a known filament (@p loaded) keep it. A used color that matches one of them
 *   (delta E <= MATCH_DELTA_E) moves there; the matching is a minimum-cost assignment, every
 *   filament takes at most one color.
 * - Every other used color goes to a slot without a known filament, its own slot first, and that
 *   slot shows the color to load.
 * - Only when the colors do not fit, the remaining ones join the nearest slot color (merged).
 * Unused slots keep their number.
 *
 * @param current Color of every slot now: the colors the model was made for.
 * @param used    Which slots the model uses.
 * @param loaded  Filament reported by every slot, nullopt when unknown.
 */
SlotPlan plan_slots(
    const std::vector<Rgba>& current,
    const std::vector<bool>& used,
    const std::vector<std::optional<Rgba>>& loaded
);

} // namespace Slic3r::Biz::Format::ColorImport
