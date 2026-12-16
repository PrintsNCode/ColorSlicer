#include "ForeignConfig.hpp"

#include <charconv>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <expat.h>
#include <nlohmann/json.hpp>

namespace Slic3r::Biz::Format::ForeignConfig {

namespace {

constexpr const char* PROJECT_SETTINGS_FILE = "Metadata/project_settings.config";
constexpr const char* MODEL_SETTINGS_FILE   = "Metadata/model_settings.config";

std::optional<std::string> read_file(Algorithms::ZipArchive& archive, const char* name)
{
    const int index = archive.locate_file(name);
    if (index < 0)
        return std::nullopt;

    mz_zip_archive_file_stat stat;
    if (!archive.stat_file(index, stat))
        return std::nullopt;

    // Those are small text files. Refuse anything absurd instead of allocating it.
    constexpr mz_uint64 MAX_SIZE = 64ull * 1024 * 1024;
    if (stat.m_uncomp_size == 0 || stat.m_uncomp_size > MAX_SIZE)
        return std::nullopt;

    std::string data(static_cast<size_t>(stat.m_uncomp_size), '\0');
    if (!archive.extract_entry_to(static_cast<mz_uint>(index), data.data(), data.size()))
        return std::nullopt;
    return data;
}

std::optional<int> parse_int(std::string_view text)
{
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        return std::nullopt;
    return value;
}

struct SettingsParser
{
    BambuColors* out;
    // Open <object>/<part> elements: id of the innermost one (-1 when none) and which kind it is.
    enum class Kind { None, Object, Part };
    std::vector<std::pair<Kind, int>> stack;
    // Inside <plate> and inside one of its <model_instance>.
    bool in_plate = false;
    bool in_plate_instance = false;
    int instance_object_id = -1;
    int instance_index = 0;
};

const char* attribute(const char** attributes, const char* name)
{
    for (; attributes[0] != nullptr; attributes += 2)
        if (std::string_view(attributes[0]) == name)
            return attributes[1];
    return nullptr;
}

void XMLCALL on_start(void* user_data, const char* name, const char** attributes)
{
    auto& parser = *static_cast<SettingsParser*>(user_data);
    const std::string_view tag(name);

    if (tag == "object" || tag == "part") {
        int id = -1;
        if (const char* id_text = attribute(attributes, "id"))
            id = parse_int(id_text).value_or(-1);
        parser.stack.emplace_back(
            tag == "object" ? SettingsParser::Kind::Object : SettingsParser::Kind::Part, id
        );
        return;
    }

    if (tag == "plate") {
        parser.in_plate = true;
        parser.out->plates.emplace_back();
        return;
    }
    if (tag == "model_instance" && parser.in_plate) {
        parser.in_plate_instance  = true;
        parser.instance_object_id = -1;
        parser.instance_index     = 0;
        return;
    }
    if (tag == "metadata" && parser.in_plate_instance) {
        const char* key   = attribute(attributes, "key");
        const char* value = attribute(attributes, "value");
        if (key == nullptr || value == nullptr)
            return;
        if (std::string_view(key) == "object_id")
            parser.instance_object_id = parse_int(value).value_or(-1);
        else if (std::string_view(key) == "instance_id")
            parser.instance_index = parse_int(value).value_or(0);
        return;
    }

    if (tag != "metadata" || parser.stack.empty())
        return;

    const char* key   = attribute(attributes, "key");
    const char* value = attribute(attributes, "value");
    if (key == nullptr || value == nullptr || std::string_view(key) != "extruder")
        return;

    const auto [kind, id] = parser.stack.back();
    const std::optional<int> extruder = parse_int(value);
    if (id < 0 || !extruder || *extruder < 1)
        return;

    if (kind == SettingsParser::Kind::Object)
        parser.out->object_extruder[id] = *extruder;
    else
        parser.out->part_extruder[id] = *extruder;
}

void XMLCALL on_end(void* user_data, const char* name)
{
    auto& parser = *static_cast<SettingsParser*>(user_data);
    const std::string_view tag(name);
    if ((tag == "object" || tag == "part") && !parser.stack.empty())
        parser.stack.pop_back();
    else if (tag == "model_instance" && parser.in_plate_instance) {
        parser.in_plate_instance = false;
        if (parser.instance_object_id > 0 && parser.instance_index >= 0 && !parser.out->plates.empty())
            parser.out->plates.back().emplace_back(parser.instance_object_id, parser.instance_index);
    } else if (tag == "plate")
        parser.in_plate = false;
}

} // namespace

std::vector<ColorImport::Rgba> parse_filament_colors(const std::string& project_settings_json)
{
    std::vector<ColorImport::Rgba> colors;
    const nlohmann::json json = nlohmann::json::parse(project_settings_json, nullptr, false);
    if (json.is_discarded() || !json.is_object())
        return colors;

    const auto it = json.find("filament_colour");
    if (it == json.end() || !it->is_array())
        return colors;

    for (const nlohmann::json& item : *it) {
        std::optional<ColorImport::Rgba> color;
        if (item.is_string())
            color = ColorImport::parse_color(item.get<std::string>());
        // Keep the position of the filament even when its color is unreadable.
        colors.push_back(color.value_or(ColorImport::Rgba{}));
    }
    return colors;
}

std::optional<std::array<double, 4>> parse_printable_area(const std::string& project_settings_json)
{
    const nlohmann::json json = nlohmann::json::parse(project_settings_json, nullptr, false);
    if (json.is_discarded() || !json.is_object())
        return std::nullopt;
    const auto it = json.find("printable_area");
    if (it == json.end() || !it->is_array() || it->size() < 3)
        return std::nullopt;

    std::array<double, 4> area{1e300, 1e300, -1e300, -1e300};
    for (const nlohmann::json& item : *it) {
        if (!item.is_string())
            return std::nullopt;
        const std::string point = item.get<std::string>();
        const size_t x = point.find('x');
        if (x == std::string::npos)
            return std::nullopt;
        // Split first: strtod alone would read "0x0" as a hexadecimal number.
        const auto number = [](const std::string& text) -> std::optional<double> {
            if (text.empty())
                return std::nullopt;
            char* end = nullptr;
            const double value = std::strtod(text.c_str(), &end);
            if (end != text.c_str() + text.size())
                return std::nullopt;
            return value;
        };
        const std::optional<double> x_value = number(point.substr(0, x));
        const std::optional<double> y_value = number(point.substr(x + 1));
        if (!x_value || !y_value)
            return std::nullopt;
        const double px = *x_value, py = *y_value;
        area[0] = std::min(area[0], px);
        area[1] = std::min(area[1], py);
        area[2] = std::max(area[2], px);
        area[3] = std::max(area[3], py);
    }
    if (area[2] - area[0] <= 0. || area[3] - area[1] <= 0.)
        return std::nullopt;
    return area;
}

std::array<double, 2> plate_origin(size_t index, size_t count, double width, double depth)
{
    const double root = std::sqrt(static_cast<double>(std::max<size_t>(count, 1)));
    const size_t cols = std::max<size_t>(1, static_cast<size_t>(std::ceil(root - 1e-9)));
    constexpr double GAP = 1. / 5.;
    const size_t col = index % cols;
    const size_t row = index / cols;
    return {static_cast<double>(col) * width * (1. + GAP), -static_cast<double>(row) * depth * (1. + GAP)};
}

void parse_model_settings(const std::string& model_settings_xml, BambuColors& out)
{
    SettingsParser state{&out, {}};

    XML_Parser parser = XML_ParserCreate(nullptr);
    if (parser == nullptr)
        return;
    XML_SetUserData(parser, &state);
    XML_SetElementHandler(parser, on_start, on_end);
    // A broken file is not an error worth reporting: whatever was read before stays.
    XML_Parse(parser, model_settings_xml.data(), static_cast<int>(model_settings_xml.size()), 1);
    XML_ParserFree(parser);
}

BambuColors read_bambu_colors(Algorithms::ZipArchive& archive)
{
    BambuColors result;

    if (const auto text = read_file(archive, PROJECT_SETTINGS_FILE)) {
        result.filament_colors = parse_filament_colors(*text);
        result.printable_area  = parse_printable_area(*text);
    }

    if (const auto text = read_file(archive, MODEL_SETTINGS_FILE)) {
        result.has_model_settings = true;
        parse_model_settings(*text, result);
    }

    return result;
}

} // namespace Slic3r::Biz::Format::ForeignConfig
