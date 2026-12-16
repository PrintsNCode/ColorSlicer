#pragma once

#include <array>
#include <optional>
#include <unordered_map>
#include <string>
#include <vector>

#include "Slic3r/Biz/Algorithms/ZipArchive.hpp"

#include "Slic3r/Biz/Format/3mf/ColorImport.hpp"

namespace Slic3r::Biz::Format::ForeignConfig {

/**
 * What BambuStudio / OrcaSlicer store next to the model about filaments.
 * Both files are optional, a missing or unreadable one just leaves its part empty.
 */
struct BambuColors
{
    /// Metadata/project_settings.config: "filament_colour". Filament n (1-based) is item n - 1.
    std::vector<ColorImport::Rgba> filament_colors;
    /// Metadata/model_settings.config: <object id> / <metadata key="extruder">. 1-based filament.
    std::unordered_map<int, int> object_extruder;
    /// Metadata/model_settings.config: <part id> / <metadata key="extruder">. 1-based filament.
    std::unordered_map<int, int> part_extruder;
    /// True when model_settings.config exists, i.e. the file was written by a Bambu-like slicer.
    bool has_model_settings = false;
    /// Metadata/model_settings.config: <plate> / <model_instance>, in plate order. Each instance is
    /// (3MF object id, index of the instance among the build items of that object).
    std::vector<std::vector<std::pair<int, int>>> plates;
    /// Metadata/project_settings.config: "printable_area" as min x, min y, max x, max y.
    std::optional<std::array<double, 4>> printable_area;
};

/**
 * Where BambuStudio / OrcaSlicer put the corner of plate @p index (0-based) in the model:
 * plates in a grid of ceil(sqrt(count)) columns, one plate and a fifth apart, rows going to -y.
 */
std::array<double, 2> plate_origin(size_t index, size_t count, double width, double depth);

BambuColors read_bambu_colors(Algorithms::ZipArchive& archive);

/// Parts of read_bambu_colors() working on text, exposed for tests.
std::vector<ColorImport::Rgba> parse_filament_colors(const std::string& project_settings_json);
void parse_model_settings(const std::string& model_settings_xml, BambuColors& out);
std::optional<std::array<double, 4>> parse_printable_area(const std::string& project_settings_json);

} // namespace Slic3r::Biz::Format::ForeignConfig
