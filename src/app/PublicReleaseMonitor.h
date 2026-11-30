#pragma once
#include <atomic>
#include <ctime>
#include <map>
#include <nlohmann/json.hpp>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace devhub {
class Db;
struct PublicManifestSource {
    long long projectId;
    std::string manifest, pluginKey, name, github;
};
struct PublicPluginRelease {
    std::string plugin, product, repository, version, tag, url, notes;
    long long id = 0;
};
using ReleaseFetch = std::function<std::string(const std::string&, unsigned long*)>;
bool validPublicSchedule(const nlohmann::json& config);
struct PublicReleaseSchedule {
    std::string mode, times;
    int minutes = 0;
    std::time_t next = 0;
    bool due(const nlohmann::json& config, std::time_t now);
};
void pollPublicReleases(Db* db, const ReleaseFetch& fetch, const std::atomic<bool>& stopping,
    std::map<long long, PublicReleaseSchedule>* schedules = nullptr);
bool newerPublicVersion(Db* db, const PublicManifestSource& source, const PublicPluginRelease& release);
void observePublicVersion(Db* db, const PublicManifestSource& source, const PublicPluginRelease& release);

class PublicReleaseMonitor {
public:
    explicit PublicReleaseMonitor(Db* db) : db_(db) {}
    ~PublicReleaseMonitor() { stop(); }
    void start();
    void stop();
private:
    Db* db_;
    std::atomic<bool> stopping_{false};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
};
}
