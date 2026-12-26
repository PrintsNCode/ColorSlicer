#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>

namespace Slic3r::Biz::Format::ColorImport {

namespace {

int hex_value(const char ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F')
        return 10 + (ch - 'A');
    return -1;
}

char hex_digit(const unsigned nibble)
{
    return static_cast<char>(nibble < 10 ? '0' + nibble : 'A' + (nibble - 10));
}

std::uint32_t pack_rgb(const Rgba& color)
{
    return (std::uint32_t(color.r) << 16) | (std::uint32_t(color.g) << 8) | std::uint32_t(color.b);
}

// CIE Lab (D65) of an sRGB color: Euclidean distance there follows what the eye sees much better than RGB.
using Lab = std::array<float, 3>;

Lab to_lab(const Rgba& color)
{
    const auto linear = [](const std::uint8_t channel) {
        const double v = channel / 255.;
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    const double r = linear(color.r), g = linear(color.g), b = linear(color.b);
    const double x = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047;
    const double y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b;
    const double z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883;
    const auto f = [](const double t) { return t > 216. / 24389. ? std::cbrt(t) : (24389. / 27. * t + 16.) / 116.; };
    const double fx = f(x), fy = f(y), fz = f(z);
    return Lab{float(116. * fy - 16.), float(500. * (fx - fy)), float(200. * (fy - fz))};
}

float lab_distance_sq(const Lab& a, const Lab& b)
{
    const float dl = a[0] - b[0], da = a[1] - b[1], db = a[2] - b[2];
    return dl * dl + da * da + db * db;
}

double lab_distance(const Lab& a, const Lab& b)
{
    return std::sqrt(double(lab_distance_sq(a, b)));
}

/**
 * For every color the index of its target, -1 for a color without one. The sum of the distances is the
 * smallest possible: a target is taken once and only by a color up to max_distance from it, a color
 * without a target counts as max_distance.
 */
std::vector<int> match_within(
    const std::vector<Lab>& colors,
    const std::vector<Lab>& targets,
    const double max_distance
)
{
    std::vector<int> match(colors.size(), -1);
    if (targets.empty() || colors.empty() || targets.size() > 16 || colors.size() > 64)
        return match;

    const std::size_t masks = std::size_t(1) << targets.size();
    const std::size_t u     = colors.size();
    const double inf        = std::numeric_limits<double>::infinity();
    std::vector<double> cost((u + 1) * masks, inf);
    std::vector<int> choice((u + 1) * masks, -2);
    cost[0] = 0.;
    for (std::size_t k = 0; k < u; ++k)
        for (std::size_t mask = 0; mask < masks; ++mask) {
            const double c = cost[k * masks + mask];
            if (c == inf)
                continue;
            const std::size_t skip = (k + 1) * masks + mask;
            if (c + max_distance < cost[skip]) {
                cost[skip]   = c + max_distance;
                choice[skip] = -1;
            }
            for (std::size_t t = 0; t < targets.size(); ++t) {
                const std::size_t bit = std::size_t(1) << t;
                const double d        = lab_distance(colors[k], targets[t]);
                if ((mask & bit) || d > max_distance)
                    continue;
                const std::size_t next = (k + 1) * masks + (mask | bit);
                if (c + d < cost[next]) {
                    cost[next]   = c + d;
                    choice[next] = int(t);
                }
            }
        }
    std::size_t best = 0;
    for (std::size_t mask = 1; mask < masks; ++mask)
        if (cost[u * masks + mask] < cost[u * masks + best])
            best = mask;
    for (std::size_t k = u, mask = best; k-- > 0;) {
        const int t = choice[(k + 1) * masks + mask];
        if (t >= 0) {
            match[k] = t;
            mask &= ~(std::size_t(1) << std::size_t(t));
        }
    }
    return match;
}

} // namespace

std::optional<Rgba> parse_color(std::string_view text)
{
    if (!text.empty() && text.front() == '#')
        text.remove_prefix(1);

    if (text.size() != 6 && text.size() != 8)
        return std::nullopt;

    std::uint8_t channels[4] = {0, 0, 0, 255};
    for (std::size_t channel = 0; channel * 2 < text.size(); ++channel) {
        const int hi = hex_value(text[channel * 2]);
        const int lo = hex_value(text[channel * 2 + 1]);
        if (hi < 0 || lo < 0)
            return std::nullopt;
        channels[channel] = static_cast<std::uint8_t>(hi * 16 + lo);
    }

    return Rgba{channels[0], channels[1], channels[2], channels[3]};
}

std::string to_hex(const Rgba& color)
{
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X", color.r, color.g, color.b);
    return buffer;
}

std::string encode_leaf_state(const unsigned state)
{
    if (state == 0)
        return {};

    // Nibbles are read from the end of the string towards its beginning, so the first nibble
    // the decoder sees (the "code") is the last character.
    if (state <= 2) {
        return std::string(1, hex_digit(state << 2));
    }

    if (state <= 16) {
        std::string result;
        result += hex_digit(state - 3);
        result += 'C';
        return result;
    }

    const unsigned extended = std::min(state, MAX_TRIANGLE_STATE) - 17;
    std::string result;
    result += hex_digit(extended >> 4);
    result += hex_digit(extended & 0xF);
    result += 'E';
    result += 'C';
    return result;
}

double distance_sq(const Rgba& a, const Rgba& b)
{
    const double red_mean = (double(a.r) + double(b.r)) / 2.;
    const double dr       = double(a.r) - double(b.r);
    const double dg       = double(a.g) - double(b.g);
    const double db       = double(a.b) - double(b.b);
    return (2. + red_mean / 256.) * dr * dr + 4. * dg * dg + (2. + (255. - red_mean) / 256.) * db * db;
}

std::size_t nearest_index(const Rgba& color, const std::vector<Rgba>& candidates)
{
    std::size_t best          = 0;
    double best_distance      = std::numeric_limits<double>::max();
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const double distance = distance_sq(color, candidates[i]);
        if (distance < best_distance) {
            best_distance = distance;
            best          = i;
        }
    }
    return best;
}

std::size_t PaletteBuilder::add(const Rgba& color, const double weight)
{
    const auto [it, inserted] = m_index_by_rgb.try_emplace(pack_rgb(color), m_entries.size());
    if (inserted)
        m_entries.push_back(Entry{color, 0.});

    m_entries[it->second].weight += weight;
    return it->second;
}

namespace {

struct QuantizeInput
{
    Rgba color;
    double weight{0.};
};

// Weighted k-means in Lab. Returns the cluster of every input and the colors of the clusters,
// ordered so that every prefix of the list is a good palette (see PaletteBuilder::build()).
PaletteResult quantize(const std::vector<QuantizeInput>& inputs, const std::size_t k_wanted)
{
    const std::size_t n = inputs.size();
    const std::size_t k = std::min(k_wanted, n);

    std::vector<Lab> lab(n);
    // The most used shades must not take all the centers: the clustering sees the square root of the usage.
    std::vector<double> weight(n);
    for (std::size_t i = 0; i < n; ++i) {
        lab[i]    = to_lab(inputs[i].color);
        weight[i] = std::sqrt(std::max(inputs[i].weight, 1e-12));
    }

    // Deterministic k-means++: first the heaviest color, then the one with the most weight * distance^2.
    std::vector<Lab> center;
    center.reserve(k);
    std::size_t first = 0;
    for (std::size_t i = 1; i < n; ++i) {
        if (inputs[i].weight > inputs[first].weight)
            first = i;
    }
    center.push_back(lab[first]);
    std::vector<float> nearest_sq(n);
    for (std::size_t i = 0; i < n; ++i)
        nearest_sq[i] = lab_distance_sq(lab[i], center[0]);
    while (center.size() < k) {
        std::size_t best = 0;
        double best_score = -1.;
        for (std::size_t i = 0; i < n; ++i) {
            const double score = weight[i] * nearest_sq[i];
            if (score > best_score) {
                best_score = score;
                best       = i;
            }
        }
        if (best_score <= 0.)
            break; // fewer different colors than centers
        center.push_back(lab[best]);
        for (std::size_t i = 0; i < n; ++i)
            nearest_sq[i] = std::min(nearest_sq[i], lab_distance_sq(lab[i], center.back()));
    }

    const auto closest = [&center](const Lab& value) {
        std::size_t best = 0;
        float best_sq    = std::numeric_limits<float>::max();
        for (std::size_t c = 0; c < center.size(); ++c) {
            const float d = lab_distance_sq(value, center[c]);
            if (d < best_sq) {
                best_sq = d;
                best    = c;
            }
        }
        return best;
    };

    std::vector<std::size_t> cluster(n, 0);
    for (int iteration = 0; iteration < 16; ++iteration) {
        bool changed = false;
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t c = closest(lab[i]);
            if (c != cluster[i]) {
                cluster[i] = c;
                changed    = true;
            }
        }
        std::vector<std::array<double, 3>> sum(center.size(), {0., 0., 0.});
        std::vector<double> total(center.size(), 0.);
        for (std::size_t i = 0; i < n; ++i) {
            for (int j = 0; j < 3; ++j)
                sum[cluster[i]][j] += weight[i] * lab[i][j];
            total[cluster[i]] += weight[i];
        }
        for (std::size_t c = 0; c < center.size(); ++c) {
            if (total[c] > 0.)
                center[c] = Lab{float(sum[c][0] / total[c]), float(sum[c][1] / total[c]), float(sum[c][2] / total[c])};
        }
        if (!changed)
            break;
    }
    for (std::size_t i = 0; i < n; ++i)
        cluster[i] = closest(lab[i]);

    // Color of a cluster: weighted mean of its members in sRGB; usage of a cluster: sum of the real usage.
    const std::size_t clusters = center.size();
    std::vector<std::array<double, 3>> rgb_sum(clusters, {0., 0., 0.});
    std::vector<double> usage(clusters, 0.);
    for (std::size_t i = 0; i < n; ++i) {
        const double w = std::max(inputs[i].weight, 1e-12);
        rgb_sum[cluster[i]][0] += w * inputs[i].color.r;
        rgb_sum[cluster[i]][1] += w * inputs[i].color.g;
        rgb_sum[cluster[i]][2] += w * inputs[i].color.b;
        usage[cluster[i]] += w;
    }
    std::vector<Rgba> cluster_color(clusters);
    std::vector<Lab> cluster_lab(clusters);
    for (std::size_t c = 0; c < clusters; ++c) {
        if (usage[c] > 0.) {
            const auto channel = [&](const int j) {
                return static_cast<std::uint8_t>(std::clamp(std::lround(rgb_sum[c][j] / usage[c]), 0L, 255L));
            };
            cluster_color[c] = Rgba{channel(0), channel(1), channel(2), 255};
        }
        cluster_lab[c] = to_lab(cluster_color[c]);
    }

    // Order: the most used first, then always the cluster with the biggest sqrt(usage) * distance to those chosen.
    std::vector<std::size_t> order;
    std::vector<bool> taken(clusters, false);
    std::vector<float> distance(clusters, std::numeric_limits<float>::max());
    while (order.size() < clusters) {
        std::size_t best = clusters;
        double best_score = -1.;
        for (std::size_t c = 0; c < clusters; ++c) {
            if (taken[c] || usage[c] <= 0.)
                continue;
            const double score = order.empty() ? usage[c] : std::sqrt(usage[c]) * std::sqrt(double(distance[c]));
            if (score > best_score) {
                best_score = score;
                best       = c;
            }
        }
        if (best == clusters)
            break;
        taken[best] = true;
        order.push_back(best);
        for (std::size_t c = 0; c < clusters; ++c)
            distance[c] = std::min(distance[c], lab_distance_sq(cluster_lab[c], cluster_lab[best]));
    }

    std::vector<unsigned> state_of_cluster(clusters, 0);
    PaletteResult result;
    for (std::size_t rank = 0; rank < order.size(); ++rank) {
        result.colors.push_back(cluster_color[order[rank]]);
        state_of_cluster[order[rank]] = static_cast<unsigned>(rank + 1);
    }
    result.state_of_input.resize(n);
    for (std::size_t i = 0; i < n; ++i)
        result.state_of_input[i] = state_of_cluster[cluster[i]];
    return result;
}

} // namespace

PaletteResult PaletteBuilder::build(std::size_t max_colors) const
{
    max_colors = std::clamp<std::size_t>(max_colors, 1, MAX_TRIANGLE_STATE);

    if (m_entries.size() > QUANTIZE_FACTOR * max_colors) {
        std::vector<QuantizeInput> inputs;
        inputs.reserve(m_entries.size());
        for (const Entry& entry : m_entries)
            inputs.push_back(QuantizeInput{entry.color, entry.weight});
        return quantize(inputs, max_colors);
    }

    // Most used first. Stable, so colors that tie keep the order in which the file introduced them.
    std::vector<std::size_t> order(m_entries.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(
        order.begin(),
        order.end(),
        [this](const std::size_t lhs, const std::size_t rhs)
        { return m_entries[lhs].weight > m_entries[rhs].weight; }
    );

    const std::size_t kept = std::min(max_colors, order.size());

    PaletteResult result;
    result.colors.reserve(kept);
    result.state_of_input.assign(m_entries.size(), 0);

    for (std::size_t rank = 0; rank < kept; ++rank) {
        result.colors.push_back(m_entries[order[rank]].color);
        result.state_of_input[order[rank]] = static_cast<unsigned>(rank + 1);
    }

    for (std::size_t rank = kept; rank < order.size(); ++rank) {
        const std::size_t id = order[rank];
        result.state_of_input[id] =
            static_cast<unsigned>(nearest_index(m_entries[id].color, result.colors) + 1);
    }

    return result;
}

std::vector<unsigned> map_to_nearest(const std::vector<Rgba>& source, const std::vector<Rgba>& target)
{
    std::vector<unsigned> result(source.size(), 0);
    if (target.empty())
        return result;

    for (std::size_t i = 0; i < source.size(); ++i)
        result[i] = static_cast<unsigned>(nearest_index(source[i], target) + 1);

    return result;
}

ExtruderPlan plan_extruders(
    const std::vector<Rgba>& file_colors, const std::vector<bool>& used, const std::size_t slot_count
)
{
    ExtruderPlan plan;
    plan.extruder_of_file_color.assign(file_colors.size(), 0);

    std::vector<std::size_t> kept; // indices into file_colors
    for (std::size_t i = 0; i < file_colors.size() && kept.size() < slot_count; ++i) {
        if (i >= used.size() || used[i])
            kept.push_back(i);
    }

    if (kept.empty())
        return plan;

    plan.extruder_colors.reserve(kept.size());
    for (const std::size_t index : kept) {
        plan.extruder_colors.push_back(file_colors[index]);
        plan.extruder_of_file_color[index] = static_cast<unsigned>(plan.extruder_colors.size());
    }

    for (std::size_t i = 0; i < file_colors.size(); ++i) {
        if (plan.extruder_of_file_color[i] == 0)
            plan.extruder_of_file_color[i] =
                static_cast<unsigned>(nearest_index(file_colors[i], plan.extruder_colors) + 1);
    }

    return plan;
}

AddedColorsPlan plan_added_colors(
    const std::vector<Rgba>& file_colors,
    const std::vector<bool>& used,
    const std::vector<std::optional<Rgba>>& extruders,
    const std::vector<std::size_t>& free_extruders
)
{
    AddedColorsPlan plan;
    plan.extruder_of_file_color.assign(file_colors.size(), 0);

    std::vector<std::size_t> used_colors;
    std::vector<Lab> used_lab;
    for (std::size_t i = 0; i < file_colors.size(); ++i)
        if (i >= used.size() || used[i]) {
            used_colors.push_back(i);
            used_lab.push_back(to_lab(file_colors[i]));
        }
    std::vector<std::size_t> shared; // extruders with a color, their colors in shared_lab
    std::vector<Lab> shared_lab;
    for (std::size_t j = 0; j < extruders.size(); ++j)
        if (extruders[j]) {
            shared.push_back(j);
            shared_lab.push_back(to_lab(*extruders[j]));
        }

    // 1. The same color is already there.
    std::vector<std::size_t> waiting; // indices of used_colors
    std::vector<bool> is_matched(shared.size(), false);
    const std::vector<int> match = match_within(used_lab, shared_lab, SAME_COLOR_DELTA_E);
    for (std::size_t k = 0; k < used_colors.size(); ++k)
        if (match[k] >= 0) {
            is_matched[std::size_t(match[k])] = true;
            plan.extruder_of_file_color[used_colors[k]] =
                unsigned(shared[std::size_t(match[k])] + 1);
        } else
            waiting.push_back(k);

    // Extruders that keep their color, for the colors without room.
    std::vector<std::size_t> printing;
    std::vector<Lab> printing_lab;
    std::vector<std::size_t> available = free_extruders;
    for (std::size_t j = 0; j < shared.size(); ++j) {
        if (is_matched[j])
            std::erase(available, shared[j]);
        if (std::find(available.begin(), available.end(), shared[j]) == available.end()) {
            printing.push_back(shared[j]);
            printing_lab.push_back(shared_lab[j]);
        }
    }

    // 2. A free extruder for every other one.
    const std::size_t taken = std::min(waiting.size(), available.size());
    for (std::size_t n = 0; n < taken; ++n) {
        const std::size_t k                = waiting[n];
        const std::size_t color            = used_colors[k];
        plan.extruder_of_file_color[color] = unsigned(available[n] + 1);
        plan.taken.emplace_back(available[n], file_colors[color]);
        printing.push_back(available[n]);
        printing_lab.push_back(used_lab[k]);
    }

    // 3. No extruder left: the nearest color.
    plan.merged = waiting.size() - taken;
    if (printing.empty())
        return plan;
    for (std::size_t n = taken; n < waiting.size(); ++n) {
        const Lab& color   = used_lab[waiting[n]];
        const auto nearest = std::min_element(
            printing_lab.begin(),
            printing_lab.end(),
            [&color](const Lab& a, const Lab& b)
            { return lab_distance_sq(color, a) < lab_distance_sq(color, b); }
        );
        plan.extruder_of_file_color[used_colors[waiting[n]]] =
            unsigned(printing[std::size_t(nearest - printing_lab.begin())] + 1);
    }
    return plan;
}

SlotPlan plan_slots(
    const std::vector<Rgba>& current,
    const std::vector<bool>& used,
    const std::vector<std::optional<Rgba>>& loaded
)
{
    const std::size_t n = current.size();
    SlotPlan plan;
    plan.new_slot_of_old.resize(n);
    plan.slot_colors = current;
    for (std::size_t i = 0; i < n; ++i)
        plan.new_slot_of_old[i] = unsigned(i + 1);

    std::vector<std::size_t> known; // slots with a reported filament
    for (std::size_t j = 0; j < n && j < loaded.size(); ++j)
        if (loaded[j]) {
            known.push_back(j);
            plan.slot_colors[j] = *loaded[j];
        }
    std::vector<std::size_t> used_slots;
    for (std::size_t i = 0; i < n; ++i)
        if (i < used.size() && used[i])
            used_slots.push_back(i);

    std::vector<Lab> current_lab(n), used_lab, known_lab;
    for (std::size_t i = 0; i < n; ++i)
        current_lab[i] = to_lab(current[i]);
    for (const std::size_t i : used_slots)
        used_lab.push_back(current_lab[i]);
    for (const std::size_t j : known)
        known_lab.push_back(to_lab(*loaded[j]));

    // 1. Used colors to matching filaments.
    std::vector<int> match(n, -1);
    const std::vector<int> filament_of = match_within(used_lab, known_lab, MATCH_DELTA_E);
    for (std::size_t k = 0; k < used_slots.size(); ++k)
        if (filament_of[k] >= 0)
            match[used_slots[k]] = int(known[std::size_t(filament_of[k])]);

    std::vector<bool> taken(n, false);
    for (const std::size_t i : used_slots)
        if (match[i] >= 0) {
            plan.new_slot_of_old[i] = unsigned(match[i] + 1);
            taken[std::size_t(match[i])] = true;
        }
    for (const std::size_t j : known)
        taken[j] = true; // a loaded filament is never repainted

    // 2. The others to slots without a known filament, their own slot first.
    std::vector<std::size_t> waiting;
    for (const std::size_t i : used_slots)
        if (match[i] < 0) {
            if (!taken[i]) {
                // Stays in its own slot: the filament there is unknown, maybe already the right one.
                taken[i] = true;
                plan.slot_colors[i] = current[i];
            } else {
                waiting.push_back(i);
            }
        }
    for (const std::size_t i : waiting) {
        std::size_t free = n;
        for (std::size_t j = 0; j < n; ++j)
            if (!taken[j] && !(j < used.size() && used[j])) {
                free = j;
                break;
            }
        if (free == n)
            for (std::size_t j = 0; j < n; ++j)
                if (!taken[j]) {
                    free = j;
                    break;
                }
        if (free < n) {
            taken[free]               = true;
            plan.new_slot_of_old[i]   = unsigned(free + 1);
            plan.slot_colors[free]    = current[i];
            plan.to_load.push_back(free);
        } else {
            plan.merged.push_back(i);
        }
    }

    // 3. No room left: the nearest color among the slots in use.
    for (const std::size_t i : plan.merged) {
        std::size_t best = 0;
        double best_d    = std::numeric_limits<double>::infinity();
        const Lab from   = current_lab[i];
        for (std::size_t j = 0; j < n; ++j) {
            if (!taken[j])
                continue;
            const double d = std::sqrt(double(lab_distance_sq(from, to_lab(plan.slot_colors[j]))));
            if (d < best_d) {
                best_d = d;
                best   = j;
            }
        }
        plan.new_slot_of_old[i] = unsigned(best + 1);
    }
    std::sort(plan.to_load.begin(), plan.to_load.end());
    return plan;
}

} // namespace Slic3r::Biz::Format::ColorImport
