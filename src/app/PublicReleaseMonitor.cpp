#include "PublicReleaseMonitor.h"
#include "ReleaseAnnouncements.h"
#include "VersionChecker.h"
#include "Db.h"
#include "WinUtil.h"
#include "devhub/Util.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <limits>
#include <map>
#include <sstream>
#include <set>
#include <string_view>
#include <vector>

namespace devhub {
namespace {
using json = nlohmann::json;
std::string stringField(const json& value, const char* key) {
    const auto found = value.find(key);
    return found != value.end() && found->is_string()
        ? found->get<std::string>() : std::string();
}

bool dailyMinutes(const std::string& text, std::set<int>& result) {
    if (text.empty() || text.size() >= 192 || text.back() == ',') return false;
    std::istringstream stream(text);
    std::string part;
    while (std::getline(stream, part, ',')) {
        part = trim(part);
        if (part.size() != 5 || part[2] != ':' ||
            part.substr(0, 2).find_first_not_of("0123456789") != std::string::npos ||
            part.find_first_not_of("0123456789", 3) != std::string::npos) return false;
        const int hour = (part[0] - '0') * 10 + part[1] - '0';
        const int minute = (part[3] - '0') * 10 + part[4] - '0';
        if (hour > 23 || minute > 59 || !result.insert(hour * 60 + minute).second) return false;
    }
    return !result.empty();
}

// Resolve wall-clock slots in local time. Skip a nonexistent spring-forward slot.
std::time_t nextDailySlot(const std::string& times, std::time_t from) {
    std::set<int> slots;
    if (!dailyMinutes(times, slots)) return 0;
    std::tm local{};
    if (localtime_s(&local, &from) != 0) return 0;
    for (int day = 0; day <= 2; ++day) {
        for (int slot : slots) {
            std::tm target = local;
            target.tm_mday += day;
            target.tm_hour = slot / 60;
            target.tm_min = slot % 60;
            target.tm_sec = 0;
            target.tm_isdst = -1;
            const auto scheduled = std::mktime(&target);
            if (scheduled >= from && target.tm_hour * 60 + target.tm_min == slot) return scheduled;
        }
    }
    return 0;
}

bool sameVersion(const std::string& lhs, const std::string& rhs) {
    const auto a = parseVersion(lhs), b = parseVersion(rhs);
    return a.valid && b.valid && compareVersions(a, b) == 0;
}

std::string githubRepository(const std::string& url, std::string* tag = nullptr) {
    constexpr const char* prefix = "https://github.com/";
    if (url.rfind(prefix, 0) != 0 || url.find_first_of("\\\r\n\t?#@") !=
            std::string::npos)
        return {};
    const std::string path = url.substr(std::char_traits<char>::length(prefix));
    const size_t ownerEnd = path.find('/');
    if (ownerEnd == std::string::npos || ownerEnd == 0) return {};
    const size_t repoEnd = path.find('/', ownerEnd + 1);
    std::string repository = path.substr(0, repoEnd);
    if (repository.size() >= 4 &&
        repository.compare(repository.size() - 4, 4, ".git") == 0)
        repository.resize(repository.size() - 4);
    if (repository.size() <= ownerEnd + 1 ||
        !std::all_of(repository.begin(), repository.end(), [](unsigned char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                   (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' ||
                   ch == '.' || ch == '/';
        }))
        return {};
    const auto owner = repository.substr(0, ownerEnd);
    const auto name = repository.substr(ownerEnd + 1);
    if (owner == "." || owner == ".." || name == "." || name == "..") return {};
    if (tag) {
        if (repoEnd == std::string::npos) return {};
        constexpr const char* releasePrefix = "/releases/download/";
        const std::string rest = path.substr(repoEnd);
        constexpr std::string_view latest = "/releases/latest/download/";
        if (rest.compare(0, latest.size(), latest) == 0 && rest.size() > latest.size() &&
            rest.find('/', latest.size()) == std::string::npos) {
            tag->clear();
            return toLower(repository);
        }
        if (rest.rfind(releasePrefix, 0) != 0) return {};
        const size_t tagBegin = std::char_traits<char>::length(releasePrefix);
        const size_t tagEnd = rest.find('/', tagBegin);
        if (tagEnd == std::string::npos || tagEnd + 1 == rest.size()) return {};
        *tag = rest.substr(tagBegin, tagEnd - tagBegin);
        if (!parseVersion(*tag).valid) return {};
    } else if (repoEnd != std::string::npos && repoEnd + 1 != path.size()) {
        return {};
    }
    std::transform(repository.begin(), repository.end(), repository.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return repository;
}

std::string changelogSection(const std::string& changelog,
                             const std::string& version) {
    std::istringstream input(changelog);
    std::string line, notes;
    bool selected = false;
    bool first = true;
    while (std::getline(input, line)) {
        if (first && line.rfind("\xef\xbb\xbf", 0) == 0) line.erase(0, 3);
        first = false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const bool markdownHeading = line.rfind("## ", 0) == 0;
        std::string heading = trim(markdownHeading ? line.substr(3) : line);
        bool dated = heading.size() > 13 && heading.compare(10, 3, " - ") == 0;
        for (size_t i = 0; dated && i < 10; ++i) {
            const bool separator = i == 4 || i == 7;
            dated = separator ? heading[i] == '-'
                : heading[i] >= '0' && heading[i] <= '9';
        }
        if (dated) heading = trim(heading.substr(13));
        if (heading.rfind("Version ", 0) == 0 || heading.rfind("version ", 0) == 0)
            heading = trim(heading.substr(7));
        if (!heading.empty() && heading.front() == '[') {
            const size_t end = heading.find(']');
            heading = end == std::string::npos ? std::string()
                : heading.substr(1, end - 1);
        } else {
            heading = heading.substr(0, heading.find_first_of(" \t:"));
        }
        const bool versionHeading = parseVersion(heading).valid;
        if (markdownHeading || versionHeading) {
            if (selected) break;
            selected = sameVersion(heading, version);
        } else if (selected) {
            if (!notes.empty()) notes += '\n';
            notes += line;
        }
    }
    return trim(notes);
}

bool selectPublicPluginRelease(const std::string& manifest,
                               const std::string& remoteKey,
                               const std::string& projectName,
                               const std::string& projectGithub,
                               PublicPluginRelease& release) {
    release = {};
    const json document = json::parse(manifest, nullptr, false);
    const json* selected = nullptr;
    if (document.is_array()) {
        if (remoteKey.empty()) return false;
        for (const auto& entry : document) {
            if (!entry.is_object()) continue;
            if (stringField(entry, "InternalName") == remoteKey ||
                stringField(entry, "Name") == remoteKey) {
                if (selected) return false;
                selected = &entry;
            }
        }
    } else if (document.is_object()) {
        if (!remoteKey.empty() && stringField(document, "InternalName") != remoteKey &&
            stringField(document, "Name") != remoteKey)
            return false;
        selected = &document;
    }
    if (!selected) return false;
    for (const char* field : {"IsTestingExclusive", "TestingExclusive"}) {
        if (selected->contains(field) &&
            (!(*selected)[field].is_boolean() || (*selected)[field].get<bool>()))
            return false;
    }
    release.version = trim(stringField(*selected, "AssemblyVersion"));
    if (!parseVersion(release.version).valid) return false;
    release.plugin = trim(stringField(*selected, "InternalName"));
    if (release.plugin.empty()) release.plugin = remoteKey;
    if (release.plugin.empty() || release.plugin.size() > 128) return false;
    release.product = trim(stringField(*selected, "Name"));
    if (release.product.empty()) release.product = projectName;
    const std::string download = stringField(*selected, "DownloadLinkUpdate");
    release.repository = githubRepository(download, &release.tag);
    if (!release.repository.empty()) {
        if (!release.tag.empty() && !sameVersion(release.tag, release.version)) return false;
    } else {
        // A GitHub download that fails validation must never select another repo.
        if (download.rfind("https://github.com/", 0) == 0) return false;
        release.tag.clear();
        release.repository = githubRepository(projectGithub);
    }
    return !release.repository.empty();
}

bool qualifyPublicPluginRelease(PublicPluginRelease& release,
                                const std::string& repositoryPayload,
                                const std::string& releasePayload) {
    release.url.clear();
    release.notes.clear();
    const json repository = json::parse(repositoryPayload, nullptr, false);
    if (!repository.is_object() || !repository.contains("private") ||
        !repository["private"].is_boolean() || repository["private"].get<bool>() ||
        githubRepository(stringField(repository, "html_url")) != release.repository)
        return false;
    const json document = json::parse(releasePayload, nullptr, false);
    const json* selected = nullptr;
    const auto matches = [&](const json& entry) {
        return entry.is_object() && entry.contains("draft") &&
            entry["draft"].is_boolean() && !entry["draft"].get<bool>() &&
            entry.contains("prerelease") && entry["prerelease"].is_boolean() &&
            !entry["prerelease"].get<bool>() &&
            !stringField(entry, "published_at").empty() &&
            sameVersion(stringField(entry, "tag_name"), release.version);
    };
    if (document.is_array()) {
        for (const auto& entry : document) {
            if (!matches(entry)) continue;
            if (selected) return false;
            selected = &entry;
        }
    } else if (matches(document)) {
        selected = &document;
    }
    if (!selected) return false;
    const std::string tag = stringField(*selected, "tag_name");
    if (!release.tag.empty() && release.tag != tag) return false;
    const std::string expectedUrl = "https://github.com/" + release.repository +
                                    "/releases/tag/" + tag;
    release.url = stringField(*selected, "html_url");
    std::string normalizedUrl = release.url;
    std::transform(normalizedUrl.begin(), normalizedUrl.end(), normalizedUrl.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    std::string normalizedExpected = expectedUrl;
    std::transform(normalizedExpected.begin(), normalizedExpected.end(),
                   normalizedExpected.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (normalizedUrl != normalizedExpected) {
        release.url.clear();
        return false;
    }
    const auto id = selected->find("id");
    if (id == selected->end() || !id->is_number_integer() ||
        (id->is_number_unsigned() && id->get<std::uint64_t>() > static_cast<std::uint64_t>((std::numeric_limits<long long>::max)()))) return false;
    release.id = id->get<long long>();
    if (release.id <= 0) return false;
    release.tag = tag;
    release.notes = trim(stringField(*selected, "body"));
    return true;
}

}

bool validPublicSchedule(const nlohmann::json& config) {
    if (config.contains("schedule_mode") && !config["schedule_mode"].is_string()) return false;
    const auto mode = config.value("schedule_mode", "interval");
    if (mode != "interval" && mode != "daily") return false;
    if (config.contains("interval_minutes")) {
        const auto& n = config.at("interval_minutes");
        if (!n.is_number_integer() || n < 1 || n > 1440) return false;
    }
    if (config.contains("daily_times") && !config["daily_times"].is_string()) return false;
    const auto times = config.value("daily_times", "");
    std::set<int> slots;
    return times.empty() ? mode == "interval" : dailyMinutes(times, slots);
}

bool PublicReleaseSchedule::due(const nlohmann::json& config, std::time_t now) {
    const auto newMode = config.value("schedule_mode", "interval");
    const auto newTimes = config.value("daily_times", "");
    const int newMinutes = config.value("interval_minutes", 30);
    if (mode != newMode || times != newTimes || minutes != newMinutes || !next) {
        mode = newMode;
        times = newTimes;
        minutes = newMinutes;
        next = mode == "daily" ? nextDailySlot(times, now - now % 60) : now;
    }
    if (!next || now < next) return false;
    next = mode == "daily" ? nextDailySlot(times, now + 1) : now + minutes * 60;
    return true;
}

void pollPublicReleases(Db* db, const ReleaseFetch& fetch, const std::atomic<bool>& stopping,
                        std::map<long long, PublicReleaseSchedule>* schedules) {
    const auto now = std::time(nullptr);
    std::set<long long> monitored;
    std::vector<PublicManifestSource> sources;
    {
        auto guard = db->guard();
        SQLite::Statement rows(db->raw(guard.token()),
            "SELECT id,remote_version_url,remote_version_key,name,github_url FROM projects "
            "WHERE archived=0 AND remote_version_url<>''");
        while (rows.executeStep()) {
            const auto id = rows.getColumn(0).getInt64();
            const auto config = releaseAnnouncementConfig(db, id);
            if (config.value("enabled", false) && config.value("public_release", false) && config.value("monitor_public", false)) {
                if (schedules) {
                    monitored.insert(id);
                    if (!(*schedules)[id].due(config, now)) continue;
                }
                sources.push_back({id, rows.getColumn(1).getString(), rows.getColumn(2).getString(),
                    rows.getColumn(3).getString(), rows.getColumn(4).getString()});
            }
        }
    }
    if (schedules) {
        for (auto it = schedules->begin(); it != schedules->end();) {
            if (!monitored.count(it->first)) it = schedules->erase(it);
            else ++it;
        }
    }
    // Shared manifests are fetched once per pass. Bound the cache independently of project count.
    std::map<std::string, std::string> manifests;
    size_t cachedBytes = 0;
    for (const auto& source : sources) {
        if (stopping) break;
        try {
            PublicPluginRelease release;
            const auto cached = manifests.find(source.manifest);
            std::string manifest;
            if (cached == manifests.end()) {
                unsigned long status = 0;
                manifest = fetch(source.manifest, &status);
                if (status != 200) manifest.clear();
                if (manifests.size() < 256 && manifest.size() <= 16 * 1024 * 1024 - cachedBytes) {
                    manifests.emplace(source.manifest, manifest);
                    cachedBytes += manifest.size();
                }
            }
            if (!selectPublicPluginRelease(cached == manifests.end() ? manifest : cached->second,
                    source.pluginKey, source.name, source.github, release) || !newerPublicVersion(db, source, release)) continue;
            unsigned long status = 0;
            const auto get = [&](const std::string& url) {
                status = 0;
                return stopping ? std::string() : fetch(url, &status);
            };
            const auto api = "https://api.github.com/repos/" + release.repository;
            const auto repository = get(api);
            if (status != 200) continue;
            const auto published = get(api + (release.tag.empty() ? "/releases?per_page=100" : "/releases/tags/" + release.tag));
            if (status != 200 || !qualifyPublicPluginRelease(release, repository, published)) continue;
            const auto branch = stringField(json::parse(repository), "default_branch");
            if (branch.empty() || branch.find_first_of("\\\r\n\t ?#") != std::string::npos) continue;
            const auto raw = "https://raw.githubusercontent.com/" + release.repository + "/" + branch + "/";
            auto changelog = get(raw + "CHANGELOG.md");
            if (status == 404) changelog = get(raw + "changelog.txt");
            if ((status != 200 && status != 404) || stopping) continue;
            if (status == 200) release.notes = changelogSection(changelog, release.version);
            observePublicVersion(db, source, release);
        } catch (const std::exception&) {
            appLog("[release] Public release check failed for project " + std::to_string(source.projectId));
        }
    }
}

void PublicReleaseMonitor::start() {
    if (thread_.joinable()) return;
    stopping_ = false;
    thread_ = std::thread([this] {
        std::map<long long, PublicReleaseSchedule> schedules;
        while (!stopping_) {
            const auto tick = std::chrono::steady_clock::now();
            try { pollPublicReleases(db_, httpGet, stopping_, &schedules); }
            catch (const std::exception&) { appLog("[release] Public release check could not complete"); }
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait_until(lock, tick + std::chrono::minutes(1), [this] { return stopping_.load(); });
        }
    });
}
void PublicReleaseMonitor::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}
}
