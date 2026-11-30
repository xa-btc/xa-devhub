#include "ReleaseAnnouncementWorker.h"
#include "ReleaseAnnouncements.h"
#include "Db.h"
#include "PacketOps.h"
#include "WinUtil.h"
#include "devhub/Util.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <vector>

namespace devhub {
namespace {
using json = nlohmann::json;
namespace fs = std::filesystem;
constexpr size_t kMaxZip = 24 * 1024 * 1024;

struct FileHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    explicit FileHandle(HANDLE handle) : value(handle) {}
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    FileHandle(FileHandle&& other) noexcept : value(other.value) { other.value = INVALID_HANDLE_VALUE; }
    ~FileHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
bool equalPathPart(const fs::path& a, const fs::path& b) {
    const auto aa = a.native(), bb = b.native();
    return CompareStringOrdinal(aa.data(), static_cast<int>(aa.size()),
                                bb.data(), static_cast<int>(bb.size()), TRUE) == CSTR_EQUAL;
}
bool contained(const fs::path& root, const fs::path& file) {
    auto a = root.begin(), b = file.begin();
    for (; a != root.end(); ++a, ++b)
        if (b == file.end() || !equalPathPart(*a, *b)) return false;
    return b != file.end();
}
bool validComponents(const fs::path& path) {
    if (!path.is_absolute() || path.native().size() > 32700 ||
        path.native().rfind(L"\\\\", 0) == 0) return false;
    for (const auto& part : path.relative_path()) {
        const std::wstring value = part.native();
        if (value.empty() || value == L"." || value == L".." ||
            value.back() == L'.' || value.back() == L' ' ||
            value.find_first_of(L":*?\"<>|") != std::wstring::npos) return false;
    }
    return true;
}
std::string readPrivateZip(const fs::path& root, const fs::path& path, json& file, bool discover) {
    if (!validComponents(root) || !validComponents(path) || !contained(root, path) ||
        narrow(path.filename().native()) != file.at("filename").get<std::string>())
        throw std::runtime_error("Private ZIP must be an exact file inside the configured project directory");
    // Lock every traversed directory, including the drive and project root,
    // without FILE_SHARE_DELETE. Reject junctions instead of following them.
    std::vector<FileHandle> directories;
    fs::path current = path.root_path();
    const auto lockDirectory = [&](const fs::path& directory) {
        FileHandle handle(CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        FILE_ATTRIBUTE_TAG_INFO info{};
        if (handle.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandleEx(handle.value,
                FileAttributeTagInfo, &info, sizeof(info)) ||
            !(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("Private ZIP directory could not be locked or is redirected");
        directories.push_back(std::move(handle));
    };
    lockDirectory(current);
    for (const auto& part : path.parent_path().relative_path()) {
        current /= part;
        lockDirectory(current);
    }
    FileHandle handle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    FILE_ATTRIBUTE_TAG_INFO info{};
    LARGE_INTEGER length{};
    if (handle.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandleEx(handle.value,
            FileAttributeTagInfo, &info, sizeof(info)) ||
        (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        GetFileType(handle.value) != FILE_TYPE_DISK || !GetFileSizeEx(handle.value, &length) ||
        length.QuadPart < 22 || length.QuadPart > static_cast<long long>(kMaxZip) ||
        (!discover && length.QuadPart != file.at("size").get<long long>()))
        throw std::runtime_error("Private ZIP is unavailable, redirected, or has changed size");
    std::string bytes(static_cast<size_t>(length.QuadPart), '\0');
    size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD count = 0;
        if (!ReadFile(handle.value, bytes.data() + offset,
            static_cast<DWORD>((std::min)(size_t(64 * 1024), bytes.size() - offset)), &count, nullptr) || count == 0)
            throw std::runtime_error("Private ZIP could not be completely read");
        offset += count;
    }
    const auto digest = sha256Hex(bytes);
    if (!digest.ok || (!discover && digest.hex != file.at("sha256").get<std::string>()) ||
        (bytes.compare(0, 4, "PK\x03\x04", 4) != 0 && bytes.compare(0, 4, "PK\x05\x06", 4) != 0))
        throw std::runtime_error("Private ZIP bytes do not match the verified release artifact");
    if (discover) {
        // A paused writer can leave a valid local header but no end-of-directory record.
        bool complete = false;
        const size_t first = bytes.size() > 65557 ? bytes.size() - 65557 : 0;
        for (size_t pos = bytes.size() - 22;; --pos) {
            if (bytes.compare(pos, 4, "PK\x05\x06", 4) == 0) {
                const size_t comment = static_cast<unsigned char>(bytes[pos + 20]) |
                    (static_cast<unsigned char>(bytes[pos + 21]) << 8);
                if (pos + 22 + comment == bytes.size()) { complete = true; break; }
            }
            if (pos == first) break;
        }
        if (!complete) throw std::runtime_error("Build ZIP is incomplete");
        file["size"] = bytes.size();
        file["sha256"] = digest.hex;
    }
    return bytes;
}
void deliver(Db* db, const ReleaseAnnouncementWork& work,
             const ReleaseAnnouncementDeliveryHooks& hooks, bool& attempted, DiscordBot* bot) {
    const auto& record = work.record;
    const auto& config = record.at("config");
    const auto& source = record.at("request");
    const auto& release = source.at("release");
    const auto preview = previewReleaseAnnouncement(config, source.at("generated_notes").get<std::string>(),
        release.at("tag").get<std::string>(), release.at("url").get<std::string>());
    const size_t cursor = record.at("cursor").get<size_t>();
    if (!preview.value("ok", false) || cursor >= preview.at("messages").size()) {
        finishReleaseAnnouncement(db, work, "failed", "", "Stored announcement could not be formatted"); return;
    }
    const bool isPublic = config.at("public_release").get<bool>();
    std::string bytes, filename;
    if (!isPublic) {
        // Verify before starting and again immediately before attaching the
        // exact bytes; middle text parts do not reread the ZIP unnecessarily.
        if (cursor == 0 || cursor + 1 == preview.at("messages").size()) {
            auto file = source.at("private_attachment");
            bytes = readPrivateZip(fs::path(widen(record.at("project_path").get<std::string>())),
                fs::path(widen(file.at("path").get<std::string>())), file, false);
        }
        if (cursor + 1 == preview.at("messages").size()) filename = source.at("private_attachment").at("filename").get<std::string>();
        else bytes.clear();
    }
    if (!releaseAnnouncementWorkCurrent(db, work)) {
        finishReleaseAnnouncement(db, work, "failed", "", "Project or announcement configuration changed before delivery"); return;
    }
    const std::string route = isPublic ? "public" : "private";
    const auto channel = config.at(route + "_channel_id").get<std::string>();
    const auto& payload = preview.at("messages")[cursor];
    ReleaseAnnouncementSendResult result;
    if (hooks.cancelled && hooks.cancelled()) result.error = "Announcement stopped before sending";
    else if (hooks.send) result = hooks.send(channel, payload, filename, bytes, attempted);
    else if (bot) {
        BotAnnouncementMessage part;
        part.content = payload.at("content").get<std::string>();
        part.roleIds = payload.at("allowed_mentions").at("roles").get<std::vector<std::string>>();
        if (payload.contains("embeds")) {
            const auto& embed = payload.at("embeds").at(0);
            part.title = embed.at("title").get<std::string>();
            part.description = embed.at("description").get<std::string>();
            part.url = embed.value("url", "");
        }
        result = bot->postAnnouncement(channel, part, filename, bytes, attempted);
    } else result.error = "Discord bot is unavailable; connect it and retry";
    if (hooks.beforeReceiptSave) hooks.beforeReceiptSave();
    finishReleaseAnnouncement(db, work, result.state, result.id, result.error);
}
} // namespace

void processReleaseAnnouncement(Db* db, const ReleaseAnnouncementWork& work,
                                const ReleaseAnnouncementDeliveryHooks& hooks, DiscordBot* bot) {
    bool attempted = false;
    try { deliver(db, work, hooks, attempted, bot); }
    catch (...) {
        // A local preparation failure is safe to retry. Once POST can have
        // reached Discord, even a database write failure requires inspection.
        finishReleaseAnnouncement(db, work, attempted ? "uncertain" : "failed", "",
            attempted ? "Delivery may exist but its receipt could not be saved; inspect Discord before retrying" :
                        "Announcement preparation failed; verify the artifact, project, and configuration");
    }
}

void pollPrivateBuildZips(Db* db) {
    struct Target { long long id; std::string root, relative; std::uint64_t revision; };
    std::vector<Target> targets;
    {
        auto guard = db->guard();
        SQLite::Statement q(db->raw(guard.token()), "SELECT id,path FROM projects WHERE archived=0 AND path<>''");
        while (q.executeStep()) {
            const auto id = q.getColumn(0).getInt64();
            const auto config = releaseAnnouncementConfig(db, id);
            if (config.value("enabled", false) && !config.value("public_release", true) &&
                !config.value("watched_zip", "").empty())
                targets.push_back({id, q.getColumn(1).getString(), config.at("watched_zip").get<std::string>(),
                                   config.at("revision").get<std::uint64_t>()});
        }
    }
    for (const auto& target : targets) {
        const fs::path root(widen(target.root));
        auto path = root / fs::path(widen(target.relative));
        path.make_preferred();
        json file = {{"path", narrow(path.native())}, {"filename", narrow(path.filename().native())}};
        try {
            readPrivateZip(root, path, file, true);
        } catch (const std::runtime_error&) {
            // Missing, locked and unfinished outputs are normal during a build.
            continue;
        }
        try {
            queueWatchedZip(db, target.id, target.root, target.relative, target.revision, file);
        } catch (const std::exception&) {
            appLog("[release] Could not queue watched ZIP for project " + std::to_string(target.id));
        }
    }
}

void ReleaseAnnouncementWorker::start(DiscordBot* bot) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (thread_.joinable()) return;
    bot_ = bot;
    stopping_ = false; signaled_ = true;
    thread_ = std::thread([this] { run(); });
}
void ReleaseAnnouncementWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true; signaled_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}
void ReleaseAnnouncementWorker::wake() {
    { std::lock_guard<std::mutex> lock(mutex_); signaled_ = true; }
    cv_.notify_one();
}
void ReleaseAnnouncementWorker::run() {
    std::string lastError;
    try { recoverInterruptedReleaseAnnouncements(db_); }
    catch (...) { appLog("[release] Interrupted announcement recovery needs inspection"); }
    auto nextZipCheck = std::chrono::steady_clock::now();
    long long seenChanges = -1, seenVersion = -1;
    for (;;) {
        bool forced = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, std::chrono::seconds(1), [this] { return stopping_ || signaled_; });
            if (stopping_) return;
            forced = signaled_; signaled_ = false;
        }
        ReleaseAnnouncementWork work;
        try {
            if (std::chrono::steady_clock::now() >= nextZipCheck) {
                nextZipCheck = std::chrono::steady_clock::now() + std::chrono::minutes(1);
                pollPrivateBuildZips(db_);
            }
            long long changes = 0, version = 0;
            {
                auto guard = db_->guard();
                changes = db_->raw(guard.token()).getTotalChanges();
                SQLite::Statement query(db_->raw(guard.token()), "PRAGMA data_version");
                if (!query.executeStep()) throw std::runtime_error("cannot read database revision");
                version = query.getColumn(0).getInt64();
            }
            if (!forced && changes == seenChanges && version == seenVersion) continue;
            seenChanges = changes; seenVersion = version;
            if (!claimReleaseAnnouncement(db_, work)) continue;
            ReleaseAnnouncementDeliveryHooks hooks;
            hooks.cancelled = [this] { std::lock_guard<std::mutex> lock(mutex_); return stopping_; };
            processReleaseAnnouncement(db_, work, hooks, bot_);
            lastError.clear();
            // Each successful part is durable before the next part can begin.
            wake();
        } catch (const std::exception& error) {
            const std::string safe = logSafe(redactHttpUrls(error.what()), 256);
            if (work.projectId != 0) {
                try { finishReleaseAnnouncement(db_, work, "uncertain", "", "Delivery state could not be saved; inspect Discord before retrying"); }
                catch (...) { /* Persisted sending state becomes uncertain after restart. */ }
            }
            if (safe != lastError) { appLog("[release] " + safe); lastError = safe; }
        } catch (...) {
            if (lastError != "unknown") appLog("[release] Announcement delivery needs inspection");
            lastError = "unknown";
        }
    }
}
} // namespace devhub
