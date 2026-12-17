#include <algorithm>
#include "Slic3r/Biz/AppVersion/AppVersionCheck.hpp"

#include "Slic3r/Biz/Network/IHttp.hpp"
#include "Slic3r/Biz/Network/ServiceConfig.hpp"
#include "Slic3r/Log.hpp"

#include <nlohmann/json.hpp>

namespace Slic3r::Biz::AppVersion {

namespace {

// ColorSlicer: a GitHub release with its notes and assets is larger than the version file of Prusa.
constexpr size_t k_version_file_size_limit{512 * 1024};
constexpr long k_download_timeout_seconds{30};

bool is_prerelease(const Semver& version)
{
    const char* prerelease = version.prerelease();
    return prerelease != nullptr && *prerelease != '\0';
}

std::optional<Semver> release_version(const nlohmann::json& release)
{
    if (!release.is_object()) {
        return std::nullopt;
    }
    const auto version_item = release.find("version");
    if (version_item == release.end() || !version_item->is_string()) {
        return std::nullopt;
    }
    const std::string& text = version_item->get_ref<const std::string&>();
    const boost::optional<Semver> version = Semver::parse(text);
    if (!version) {
        SPDLOG_WARN("Version file has an invalid version: {}", text);
        return std::nullopt;
    }
    return *version;
}

bool is_skipped(const Semver& version, const std::string& skipped)
{
    const boost::optional<Semver> skipped_version = Semver::parse(skipped);
    return skipped_version && version <= *skipped_version;
}

} // namespace

OnlineVersions newest_versions(const std::string& version_file)
{
    OnlineVersions newest;

    const nlohmann::json root = nlohmann::json::parse(version_file, nullptr, false);

    // ColorSlicer: GitHub API, one release ({"tag_name": "v3.0.0-beta1-colorslicer.2", ...}) or a list.
    const auto from_github = [&newest](const nlohmann::json& release)
    {
        if (!release.is_object() || release.value("draft", false)) {
            return;
        }
        const auto tag = release.find("tag_name");
        if (tag == release.end() || !tag->is_string()) {
            return;
        }
        std::string text = tag->get<std::string>();
        if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) {
            text.erase(0, 1);
        }
        const boost::optional<Semver> version = Semver::parse(text);
        if (!version) {
            SPDLOG_WARN("Release tag is not a version: {}", text);
            return;
        }
        std::optional<Semver>& highest = is_prerelease(*version) ? newest.prerelease : newest.release;
        if (!highest || *highest < *version) {
            highest = *version;
        }
    };
    if (root.is_object() && root.contains("tag_name")) {
        from_github(root);
        return newest;
    }
    if (root.is_array()) {
        for (const nlohmann::json& release : root) {
            from_github(release);
        }
        return newest;
    }

    if (!root.is_object()) {
        SPDLOG_ERROR("Version file is not a JSON object");
        return newest;
    }
    const auto releases = root.find("releases");
    if (releases == root.end() || !releases->is_array()) {
        SPDLOG_ERROR("Version file has no list of releases");
        return newest;
    }

    for (const nlohmann::json& release : *releases) {
        const std::optional<Semver> version = release_version(release);
        if (!version) {
            continue;
        }
        std::optional<Semver>& highest = is_prerelease(*version) ? newest.prerelease : newest.release;
        if (!highest || *highest < *version) {
            highest = version;
        }
    }
    return newest;
}

OnlineVersions fetch_newest_versions(JThread::StopToken stop_token)
{
    OnlineVersions result;

    std::unique_ptr<Network::IHttp> http = Network::IHttp::create(
        Network::IHttp::RequestMethod::Get,
        Network::ServiceConfig::instance().app_version_url(),
        [](Network::IHttp::Retry, bool&) {}
    );
    http->size_limit(k_version_file_size_limit);
    http->timeout_total(k_download_timeout_seconds);
    http->on_complete([&result](std::string body, unsigned) { result = newest_versions(body); });
    http->on_error(
        [](std::string, std::string error, unsigned status)
        { SPDLOG_ERROR("Downloading the version file failed. Status: {}, Error: {}", status, error); }
    );
    http->on_progress([&stop_token](Network::IHttp::Progress, bool& cancel)
                      { cancel = stop_token.stop_requested(); });
    http->perform_sync();

    return result;
}

bool should_notify(
    const Semver& online,
    const Semver& current,
    const std::optional<Semver>& last_notified,
    const std::string& skipped
)
{
    if (online <= current || is_skipped(online, skipped)) {
        return false;
    }
    return !last_notified || *last_notified < online;
}

std::optional<OnlineVersion> version_to_notify(
    const OnlineVersions& online,
    const Semver& current,
    const OnlineVersions& last_notified,
    const std::string& skipped_release,
    const std::string& skipped_prerelease
)
{
    if (online.release && current < *online.release && !is_skipped(*online.release, skipped_release)) {
        if (last_notified.release && *online.release <= *last_notified.release) {
            return std::nullopt;
        }
        return OnlineVersion{*online.release, false};
    }

    if (!online.prerelease || (online.release && *online.prerelease <= *online.release)) {
        return std::nullopt;
    }
    if (!should_notify(*online.prerelease, current, last_notified.prerelease, skipped_prerelease)) {
        return std::nullopt;
    }
    return OnlineVersion{*online.prerelease, true};
}

std::string colorslicer_display_version(const std::string& version)
{
    const std::string marker = "-colorslicer.";
    const size_t at          = version.rfind(marker);
    if (at == std::string::npos) {
        return version;
    }
    const std::string number = version.substr(at + marker.size());
    if (number.empty() || !std::ranges::all_of(number, [](char c) { return c >= '0' && c <= '9'; })) {
        return version;
    }
    const std::string base = version.substr(0, at);
    std::string stage;
    if (const size_t dash = base.find('-'); dash != std::string::npos) {
        // Trailing digits of the pre-release, "1" of "beta1".
        size_t end = base.size();
        size_t begin = end;
        while (begin > dash + 1 && base[begin - 1] >= '0' && base[begin - 1] <= '9') {
            --begin;
        }
        stage = base.substr(begin, end - begin);
    }
    if (stage.empty()) {
        stage = base.substr(0, base.find('.'));
    }
    return stage + "." + (number.size() < 2 ? "0" + number : number);
}

} // namespace Slic3r::Biz::AppVersion
