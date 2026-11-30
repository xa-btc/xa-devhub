#pragma once
#include <nlohmann/json.hpp>
#include <cstdint>
#include <string>

namespace devhub {
struct App;
struct ReleaseAnnouncementUi {
    long long projectId = 0;
    std::uint64_t revision = 0;
    bool loaded = false, enabled = false, publicRelease = true;
    bool monitorPublic = false;
    char watchedZip[1024]{};
    int scheduleMode = 0, intervalMinutes = 30;
    char dailyTimes[192]{};
    int format = 0, databaseChanges = -1;
    double nextRefresh = 0;
    char publicChannel[32]{}, privateChannel[32]{};
    char messageTemplate[4096] = "[automated message]";
    nlohmann::json config, history, preview, pendingRetry;
    std::string error;
};
void drawReleaseAnnouncements(App& app);
}
