#include "ReleaseAnnouncementSelftest.h"
#include "ReleaseAnnouncements.h"
#include "PublicReleaseMonitor.h"
#include "ReleaseAnnouncementWorker.h"
#include "Db.h"
#include "PacketOps.h"
#include "WinUtil.h"

#include <windows.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace devhub {
namespace {
using json = nlohmann::json;
namespace fs = std::filesystem;


json fixtureEvent(long long project, long long id = 200, const std::string& notes = "- Added release announcements.") {
    const std::string repo = "example/Fixture";
    json release = {{"id", id}, {"tag", "v1.0/preview"},
        {"url", "https://github.com/example/Fixture/releases/tag/v1.0/preview"},
        {"body", "New release notes"}, {"commit", std::string(40, 'a')},
        {"draft", false}, {"prerelease", false}, {"published_at", "2026-11-10T00:00:00Z"},
        {"assets", json::array({{{"id", 300}, {"name", "latest.zip"}, {"size", 256},
            {"sha256", std::string(64, 'a')},
            {"url", "https://github.com/example/Fixture/releases/download/v1.0/preview/latest.zip"}}})}};
    json previous = {{"id", 199}, {"tag", "v0.9"},
        {"url", "https://github.com/example/Fixture/releases/tag/v0.9"}, {"body", "Old release notes"}};
    return {{"schema", "xa.devhub.release-handoff/v1"}, {"project_id", project}, {"repository", repo},
        {"previous_release", previous}, {"release", release}, {"generated_notes", notes},
        {"notes_source", {{"old_body_sha256", sha256Hex("Old release notes").hex},
            {"new_body_sha256", sha256Hex("New release notes").hex}, {"skill_sha256", std::string(64, 'b')}}}};
}
long long addProject(Db& db, const fs::path& root) {
    auto guard = db.guard();
    SQLite::Statement insert(db.raw(guard.token()),
        "INSERT INTO projects(name,slug,path,github_url,created_at,updated_at) VALUES(?,?,?,?,?,?)");
    insert.bind(1, "Release fixture"); insert.bind(2, "release-fixture"); insert.bind(3, narrow(root.native()));
    insert.bind(4, "https://github.com/example/Fixture.git"); insert.bind(5, "2026-11-10T00:00:00Z");
    insert.bind(6, "2026-11-10T00:00:00Z"); insert.exec();
    return db.raw(guard.token()).getLastInsertRowid();
}
json eventById(Db& db, long long project, const std::string& id) {
    const auto history = listReleaseAnnouncements(&db, project, 100);
    if (history.value("ok", false))
        for (const auto& event : history.at("events"))
            if (event.value("release_id", "") == id) return event;
    return json();
}
} // namespace

int runReleaseAnnouncementSelftest() {
    int failures = 0;
    const auto check = [&](bool condition, const char* name) {
        std::printf("  [%s] release announcements: %s\n", condition ? "PASS" : "FAIL", name);
        if (!condition) ++failures;
    };
    const fs::path temporary = fs::temp_directory_path() /
        ("devhub-release-selftest-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    bool ownedCreated = false;
    try {
        PublicReleaseSchedule interval, daily;
        check(interval.due(json::object(), 1000) && !interval.due(json::object(), 2799) &&
              interval.due(json::object(), 2800), "legacy interval defaults to 30 minutes");
        const json shorter = {{"interval_minutes", 5}};
        check(interval.due(shorter, 2801) && !interval.due(shorter, 3100) && interval.due(shorter, 3101),
              "edited interval takes effect independently");
        const json wallClock = {{"schedule_mode", "daily"}, {"daily_times", "09:00, 13:30"}};
        std::tm morning{};
        morning.tm_year = 126; morning.tm_mon = 10; morning.tm_mday = 18;
        morning.tm_hour = 9; morning.tm_isdst = -1;
        const auto nine = std::mktime(&morning);
        check(validPublicSchedule(wallClock) && !daily.due(wallClock, nine - 60) &&
              daily.due(wallClock, nine) && !daily.due(wallClock, nine + 30) &&
              daily.due(wallClock, nine + 270 * 60) && !daily.due(wallClock, nine + 271 * 60),
              "daily checks follow two local times and skip intermediate ticks");
        check(!validPublicSchedule({{"schedule_mode", "daily"}}) &&
              !validPublicSchedule({{"daily_times", "24:00"}}) &&
              !validPublicSchedule({{"daily_times", "09:00,09:00"}}) &&
              !validPublicSchedule({{"interval_minutes", 0}}),
              "invalid daily slots and intervals are rejected");
        ownedCreated = fs::create_directory(temporary);
        if (!ownedCreated) throw std::runtime_error("disposable fixture directory already exists");
        {
            Db db(narrow((temporary / "fixture.db").native()));
            const long long project = addProject(db, temporary);
            json config = releaseAnnouncementConfig(&db, project);
            check(config.value("ok", false) && !config.value("enabled", true), "new projects are opt-in");
            config = saveReleaseAnnouncementConfig(&db, project, {
                {"expected_revision", 0}, {"enabled", true}, {"public_release", true},
                {"public_channel_id", "223456789012345678"},
                {"message_template", "<@&423456789012345678> Updates: [automated message]"}, {"format", "plain"}});
            check(config.value("ok", false) && config.at("public_channel_id") == "223456789012345678",
                  "bot-only announcement configuration retains its channel");
            auto legacy = config;
            legacy.erase("ok");
            legacy["public_webhook_url"] = "retired";
            legacy["private_webhook_url"] = "retired";
            {
                auto guard = db.guard();
                db.setSetting(guard.token(), "release_announcement_webhook_config_" + std::to_string(project), legacy.dump());
            }
            config = releaseAnnouncementConfig(&db, project);
            check(config.value("ok", false) && !config.contains("public_webhook_url") && !config.contains("private_webhook_url"),
                  "older configuration retains settings and discards retired credentials");
            const auto stale = saveReleaseAnnouncementConfig(&db, project, {{"expected_revision", 0}, {"enabled", false}});
            check(!stale.value("ok", true) && stale.value("code", "") == "conflict", "stale configuration edits are rejected");
            check(!saveReleaseAnnouncementConfig(&db, project, {{"expected_revision", config.at("revision")}, {"public_webhook_url", "retired"}}).value("ok", true),
                  "announcement API rejects retired sender settings");
            const auto preview = previewReleaseAnnouncement(config, std::string(5000, 'x'), "v1.0");
            bool bounded = preview.value("ok", false) && preview.at("messages").size() == 3;
            for (const auto& message : preview.at("messages")) bounded = bounded && message.at("content").get<std::string>().size() <= 2000 && message.at("allowed_mentions").at("parse").empty();
            check(bounded && preview.at("messages")[0].at("allowed_mentions").at("roles") == json::array({"423456789012345678"}), "long messages split without unrestricted mentions");
            json codeConfig = config; codeConfig["format"] = "codeblock";
            check(!previewReleaseAnnouncement(codeConfig, "```powershell\ncommand\n```").value("ok", true), "code-block formatting refuses existing fences without altering commands");
            json embedConfig = config; embedConfig["format"] = "embed";
            const auto embeds = previewReleaseAnnouncement(embedConfig, std::string(9000, 'x'));
            check(embeds.value("ok", false) && embeds.at("messages").size() == 3 &&
                embeds.at("messages")[0].at("embeds")[0].at("description").get<std::string>().size() <= 4096, "embeds preserve all notes within per-message limits");
            const auto unicodeTitle = previewReleaseAnnouncement(embedConfig, "Notes", std::string(199, 'a') + "\xE2\x82\xAC" + "z");
            check(unicodeTitle.value("ok", false) && unicodeTitle.at("messages")[0].at("embeds")[0].at("title") == std::string(199, 'a'),
                "embed title truncation preserves UTF-8 boundaries");

            json source = fixtureEvent(project);
            auto submitted = submitReleaseAnnouncement(&db, source);
            check(submitted.value("ok", false) && submitted.value("release_id", "") == "200", "verified mixed-case repository and slash-tag release handoff is accepted");
            auto duplicate = submitReleaseAnnouncement(&db, source);
            check(duplicate.value("ok", false) && duplicate.value("duplicate", false), "identical handoff is idempotent");
            json changed = source; changed["generated_notes"] = "Different notes";
            check(!submitReleaseAnnouncement(&db, changed).value("ok", true), "changed payload cannot reuse the same release identity");
            json wrongRepo = fixtureEvent(project, 201); wrongRepo["repository"] = "other/repo";
            check(!submitReleaseAnnouncement(&db, wrongRepo).value("ok", true), "unassigned repository is rejected");
            json wrongHash = fixtureEvent(project, 201); wrongHash["notes_source"]["new_body_sha256"] = std::string(64, 'c');
            check(!submitReleaseAnnouncement(&db, wrongHash).value("ok", true), "notes provenance must bind the exact release bodies");
            json publicArtifact = fixtureEvent(project, 201); publicArtifact["private_attachment"] = {{"path", "private.zip"}};
            check(!submitReleaseAnnouncement(&db, publicArtifact).value("ok", true), "public routes cannot accept a private artifact");
            ReleaseAnnouncementWork work;
            check(claimReleaseAnnouncement(&db, work) && work.releaseId == 200, "claim persists sending before transport");
            ReleaseAnnouncementDeliveryHooks hooks;
            int calls = 0;
            hooks.send = [&](const std::string&, const json&, const std::string&, const std::string&, bool& attempted) {
                ++calls; attempted = true; return ReleaseAnnouncementSendResult{"sent", "523456789012345678", ""};
            };
            hooks.beforeReceiptSave = [] { throw std::runtime_error("injected persistence failure"); };
            processReleaseAnnouncement(&db, work, hooks);
            auto current = eventById(db, project, "200");
            check(calls == 1 && current.value("status", "") == "uncertain", "accepted POST followed by persistence failure requires uncertain recovery");
            check(!retryReleaseAnnouncement(&db, project, "200", current.at("revision").get<std::uint64_t>()).value("ok", true), "uncertain delivery requires explicit duplicate-risk acknowledgement");
            auto retry = retryReleaseAnnouncement(&db, project, "200", current.at("revision").get<std::uint64_t>(), true);
            check(retry.value("ok", false) && claimReleaseAnnouncement(&db, work), "explicit uncertain retry requeues only Discord delivery");
            recoverInterruptedReleaseAnnouncements(&db);
            current = eventById(db, project, "200");
            check(current.value("status", "") == "uncertain" && !claimReleaseAnnouncement(&db, work), "restart recovery never blindly repeats an interrupted POST");
            retry = retryReleaseAnnouncement(&db, project, "200", current.at("revision").get<std::uint64_t>(), true);
            check(retry.value("ok", false) && claimReleaseAnnouncement(&db, work), "recovered uncertainty remains explicitly retryable");
            hooks.beforeReceiptSave = {};
            processReleaseAnnouncement(&db, work, hooks);
            check(eventById(db, project, "200").value("status", "") == "delivered", "confirmed message receipt finishes the announcement");

            const auto multipart = submitReleaseAnnouncement(&db, fixtureEvent(project, 202, std::string(5000, 'z')));
            check(multipart.value("ok", false) && claimReleaseAnnouncement(&db, work), "multipart release enters the delivery lane");
            finishReleaseAnnouncement(&db, work, "sent", "623456789012345678", "");
            config = saveReleaseAnnouncementConfig(&db, project, {{"expected_revision", config.at("revision")}});
            const bool claimedAfterConfig = claimReleaseAnnouncement(&db, work);
            current = eventById(db, project, "202");
            check(!claimedAfterConfig && current.value("status", "") == "failed", "queued parts stop on configuration revision changes");
            retry = retryReleaseAnnouncement(&db, project, "202", current.at("revision").get<std::uint64_t>());
            check(retry.value("ok", false), "restored effective configuration permits partial delivery recovery despite newer revision");
            while (claimReleaseAnnouncement(&db, work)) finishReleaseAnnouncement(&db, work, "sent", "723456789012345678", "");
            current = eventById(db, project, "202");
            check(current.value("status", "") == "delivered" && current.at("message_ids").size() == 3, "partial retry resumes at the first unconfirmed message");
            long long before = 0, after = 0;
            { auto guard = db.guard(); before = db.raw(guard.token()).getTotalChanges(); }
            bool idle = true;
            for (int pass = 0; pass < 20; ++pass) idle = !claimReleaseAnnouncement(&db, work) && idle;
            { auto guard = db.guard(); after = db.raw(guard.token()).getTotalChanges(); }
            check(idle && before == after, "twenty idle claim passes produce zero database writes");

            const fs::path privateRoot = temporary / "private-project";
            fs::create_directory(privateRoot);
            {
                auto guard = db.guard();
                SQLite::Statement update(db.raw(guard.token()), "UPDATE projects SET path=? WHERE id=?");
                update.bind(1, narrow(privateRoot.native())); update.bind(2, project); update.exec();
            }
            std::string zip("PK\x05\x06", 4); zip.append(18, '\0');
            const fs::path privateZip = privateRoot / "private.zip";
            { std::ofstream output(privateZip, std::ios::binary); output.write(zip.data(), static_cast<std::streamsize>(zip.size())); }
            config = saveReleaseAnnouncementConfig(&db, project, {{"expected_revision", config.at("revision")},
                {"public_release", false}, {"private_channel_id", "823456789012345678"}});
            check(config.value("ok", false), "private route is separately configured");
            const auto privateSource = [&](long long releaseId) {
                json value = fixtureEvent(project, releaseId);
                value["private_attachment"] = {{"path", narrow(privateZip.native())}, {"filename", "private.zip"},
                    {"size", zip.size()}, {"sha256", sha256Hex(zip).hex}};
                return value;
            };
            hooks.send = [&](const std::string& channel, const json&, const std::string& filename, const std::string& bytes, bool& attempted) {
                ++calls; attempted = true;
                check(channel == "823456789012345678" && filename == "private.zip" && bytes == zip,
                    "private sender receives only the exact verified ZIP and private destination");
                return ReleaseAnnouncementSendResult{"sent", "923456789012345678", ""};
            };
            check(submitReleaseAnnouncement(&db, privateSource(203)).value("ok", false) && claimReleaseAnnouncement(&db, work), "private receipt is accepted and claimed");
            processReleaseAnnouncement(&db, work, hooks);
            check(eventById(db, project, "203").value("status", "") == "delivered", "private attachment completes only with a confirmed message receipt");
            json wrongZip = privateSource(204); wrongZip["private_attachment"]["sha256"] = std::string(64, 'd');
            const int beforeWrongZip = calls;
            check(submitReleaseAnnouncement(&db, wrongZip).value("ok", false) && claimReleaseAnnouncement(&db, work), "changed-ZIP fixture is queued for preflight");
            processReleaseAnnouncement(&db, work, hooks);
            check(calls == beforeWrongZip && eventById(db, project, "204").value("status", "") == "failed", "changed private ZIP is rejected before invoking transport");
            json outsideZip = privateSource(205);
            outsideZip["private_attachment"]["path"] = narrow((temporary / "private.zip").native());
            { std::ofstream output(temporary / "private.zip", std::ios::binary); output.write(zip.data(), static_cast<std::streamsize>(zip.size())); }
            check(submitReleaseAnnouncement(&db, outsideZip).value("ok", false) && claimReleaseAnnouncement(&db, work), "outside-project fixture is queued for preflight");
            processReleaseAnnouncement(&db, work, hooks);
            check(calls == beforeWrongZip && eventById(db, project, "205").value("status", "") == "failed", "outside-project private bytes never reach transport");
            check(submitReleaseAnnouncement(&db, privateSource(206)).value("ok", false) && claimReleaseAnnouncement(&db, work),
                  "private bot route claims a verified ZIP");
            hooks.send = [&](const std::string& channel, const json& payload,
                             const std::string& filename, const std::string& bytes, bool& attempted) {
                attempted = true;
                check(channel == "823456789012345678" && filename == "private.zip" && bytes == zip &&
                      payload.at("allowed_mentions").at("parse").empty(), "bot route preserves channel, exact ZIP and restricted mentions");
                return ReleaseAnnouncementSendResult{"sent", "923456789012345678", ""};
            };
            processReleaseAnnouncement(&db, work, hooks);
            check(eventById(db, project, "206").value("status", "") == "delivered", "bot route records confirmed delivery");
            auto watch = saveReleaseAnnouncementConfig(&db, project, {{"expected_revision", config.at("revision")}, {"watched_zip", "private.zip"}});
            check(watch.value("ok", false), "private build target saves without a GitHub handoff");
            pollPrivateBuildZips(&db);
            check(!claimReleaseAnnouncement(&db, work), "watcher skips ZIP already confirmed by manual handoff");
            watch = saveReleaseAnnouncementConfig(&db, project, {{"expected_revision", watch.at("revision")}, {"watched_zip", "output.zip"}});
            check(watch.value("ok", false), "watcher accepts a target before it exists");
            const auto output = privateRoot / "output.zip";
            const auto writeOutput = [&](const std::string& contents) {
                std::ofstream stream(output, std::ios::binary);
                stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
            };
            writeOutput(std::string("PK\x03\x04", 4) + std::string(60, 'a'));
            pollPrivateBuildZips(&db);
            check(!claimReleaseAnnouncement(&db, work), "partial build output waits for ZIP completion");
            writeOutput(zip);
            pollPrivateBuildZips(&db);
            if (!claimReleaseAnnouncement(&db, work)) throw std::runtime_error("first watched ZIP did not queue");
            check(releaseAnnouncementWorkCurrent(&db, work), "watched ZIP is bound to project and route");
            hooks.send = [&](const std::string& channel, const json&, const std::string& name,
                             const std::string& bytes, bool& attempted) {
                attempted = true;
                check(name == "output.zip" && bytes == zip && channel == "823456789012345678",
                      "watched file and private channel reach sender together");
                return ReleaseAnnouncementSendResult{"sent", "923456789012345678", ""};
            };
            processReleaseAnnouncement(&db, work, hooks);
            writeOutput(zip);
            pollPrivateBuildZips(&db);
            check(!claimReleaseAnnouncement(&db, work), "rewriting identical bytes causes no upload");
            zip[20] = 1; zip += 'a'; writeOutput(zip);
            pollPrivateBuildZips(&db);
            if (!claimReleaseAnnouncement(&db, work)) throw std::runtime_error("changed watched ZIP did not queue");
            finishReleaseAnnouncement(&db, work, "uncertain", "", "fixture receipt lost");
            pollPrivateBuildZips(&db);
            check(!claimReleaseAnnouncement(&db, work), "uncertain watched upload waits for explicit retry");
            {
                auto guard = db.guard();
                db.setSetting(guard.token(), "release_announcement_webhook_config_" + std::to_string(project), "{malformed");
                before = db.raw(guard.token()).getTotalChanges();
            }
            check(!releaseAnnouncementConfig(&db, project).value("ok", true) &&
                !saveReleaseAnnouncementConfig(&db, project, {{"expected_revision", 0}, {"enabled", false}}).value("ok", true),
                "malformed stored configuration fails closed on reads and edits");
            {
                auto guard = db.guard();
                after = db.raw(guard.token()).getTotalChanges();
                check(before == after && db.getSetting(guard.token(), "release_announcement_webhook_config_" + std::to_string(project)) == "{malformed",
                    "malformed configuration is preserved without writes");
            }
        }
        long long project = 0;
        {
            Db db(narrow((temporary / "monitor.db").native()));
            project = addProject(db, temporary);
            const std::string manifest = "https://example.invalid/plugins.json";
            {
                auto guard = db.guard();
                SQLite::Statement set(db.raw(guard.token()), "UPDATE projects SET remote_version_url=?,remote_version_key=? WHERE id=?");
                set.bind(1, manifest); set.bind(2, "Fixture"); set.bind(3, project); set.exec();
            }
            bool prerelease = false, missingNotes = false;
            int version = 1, calls = 0;
            const std::atomic<bool> stopping{false};
            const auto poll = [&] {
                pollPublicReleases(&db, [&](const std::string& url, unsigned long* status) -> std::string {
                    ++calls;
                    *status = 200;
                    const std::string tag = "v1." + std::to_string(version);
                    const std::string repo = "https://github.com/example/Fixture";
                    if (url == manifest) return json::array({{{"InternalName", "Fixture"}, {"AssemblyVersion", tag.substr(1)},
                        {"DownloadLinkUpdate", repo + "/releases/download/" + tag + "/latest.zip"}}}).dump();
                    if (url == "https://api.github.com/repos/example/fixture")
                        return json{{"private", false}, {"html_url", repo}, {"default_branch", "main"}}.dump();
                    if (url == "https://api.github.com/repos/example/fixture/releases/tags/" + tag)
                        return json{{"id", 300 + version}, {"draft", false}, {"prerelease", prerelease}, {"published_at", "today"},
                            {"tag_name", tag}, {"html_url", repo + "/releases/tag/" + tag}, {"body", "Fallback"}}.dump();
                    if (url == "https://raw.githubusercontent.com/example/fixture/main/changelog.txt")
                        return missingNotes ? "## v0.1\nOld notes" : "Version " + tag + "\nMatching notes\n## v0.1\nOld notes";
                    *status = 404;
                    return {};
                }, stopping);
            };
            poll();
            check(calls == 0, "disabled monitoring performs no network requests");
            auto config = saveReleaseAnnouncementConfig(&db, project, {{"expected_revision", 0}, {"enabled", true},
                {"monitor_public", true}, {"schedule_mode", "daily"}, {"daily_times", "09:00, 13:30"}, {"public_channel_id", "223456789012345678"}});
            if (!config.value("ok", false)) throw std::runtime_error("public monitor fixture configuration failed");
            poll();
            check(listReleaseAnnouncements(&db, project).at("events").empty(), "first public version establishes a silent baseline");
            int before = calls;
            auto guard = db.guard();
            const auto changes = db.raw(guard.token()).getTotalChanges();
            guard.unlock();
            poll();
            {
                auto locked = db.guard();
                check(calls == before + 1 && changes == db.raw(locked.token()).getTotalChanges(),
                    "unchanged public version only reads the manifest and performs no writes");
            }
            version = 2; prerelease = true; poll();
            prerelease = false; missingNotes = true; poll();
            check(listReleaseAnnouncements(&db, project).at("events").empty(), "prerelease and missing canonical version section defer delivery");
            missingNotes = false; poll();
            ReleaseAnnouncementWork work;
            if (!claimReleaseAnnouncement(&db, work)) throw std::runtime_error("monitor did not queue the new version");
            check(work.releaseId == 302 && work.record.at("request").at("generated_notes") == "Release fixture v1.2\nhttps://github.com/example/Fixture/releases/tag/v1.2\n\nMatching notes" &&
                releaseAnnouncementWorkCurrent(&db, work), "text changelog supplies the matching notes to the configured delivery worker");
            auto handoff = fixtureEvent(project, 302);
            auto& release = handoff["release"];
            release["tag"] = "v1.2"; release["url"] = "https://github.com/example/Fixture/releases/tag/v1.2";
            release["assets"][0]["url"] = "https://github.com/example/Fixture/releases/download/v1.2/latest.zip";
            check(submitReleaseAnnouncement(&db, handoff).value("duplicate", false), "manual publication after discovery shares the event");
            finishReleaseAnnouncement(&db, work, "rejected", "", "definitive HTTP rejection");
            poll();
            if (!claimReleaseAnnouncement(&db, work)) throw std::runtime_error("rejected monitor event did not retry");
            finishReleaseAnnouncement(&db, work, "uncertain", "", "receipt lost");
            poll();
            check(!claimReleaseAnnouncement(&db, work) && eventById(db, project, "302").value("status", "") == "uncertain",
                "scheduled checks preserve uncertain outcomes");
            version = 3;
            handoff["release"]["id"] = 303; release["tag"] = "v1.3"; release["url"] = "https://github.com/example/Fixture/releases/tag/v1.3";
            release["assets"][0]["url"] = "https://github.com/example/Fixture/releases/download/v1.3/latest.zip";
            check(submitReleaseAnnouncement(&db, handoff).value("ok", false), "manual publisher can queue before discovery");
            poll();
            check(listReleaseAnnouncements(&db, project).at("events").size() == 2 &&
                claimReleaseAnnouncement(&db, work) && work.record.at("request").at("schema") == "xa.devhub.release-handoff/v1",
                "discovery preserves an existing manual handoff");
            auto lk = db.guard();
            SQLite::Statement clear(db.raw(lk.token()), "UPDATE projects SET remote_version_url='' WHERE id=?");
            clear.bind(1, project);
            clear.exec();
        }
        {
            Db reopened(narrow((temporary / "monitor.db").native()));
            const auto saved = releaseAnnouncementConfig(&reopened, project);
            check(saved.value("schedule_mode", "") == "daily" && saved.value("daily_times", "") == "09:00, 13:30",
                  "project schedule survives reopening");
            int requests = 0;
            const std::atomic<bool> stopping{false};
            pollPublicReleases(&reopened, [&](const std::string&, unsigned long*) {
                ++requests;
                return std::string();
            }, stopping);
            check(requests == 0, "enabled scheduled monitor makes zero requests after clearing the URL and reopening");
        }
    } catch (const std::exception& error) {
        ++failures;
        std::printf("  [FAIL] release announcement fixture: %s\n", error.what());
    } catch (...) {
        ++failures; std::printf("  [FAIL] release announcement fixture: unknown failure\n");
    }
    std::error_code cleanup;
    // Only the uniquely created disposable fixture directory is removed.
    if (ownedCreated) fs::remove_all(temporary, cleanup);
    return failures;
}
} // namespace devhub
