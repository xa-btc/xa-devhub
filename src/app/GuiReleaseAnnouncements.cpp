#include "GuiInternal.h"
#include "ReleaseAnnouncements.h"

namespace devhub {
namespace {
constexpr const char* formats[] = {"plain", "embed", "codeblock"};

nlohmann::json editedConfig(const ReleaseAnnouncementUi& ui) {
    return {{"enabled", ui.enabled}, {"public_release", ui.publicRelease},
        {"monitor_public", ui.monitorPublic && ui.publicRelease}, {"expected_revision", ui.revision},
        {"schedule_mode", ui.scheduleMode ? "daily" : "interval"}, {"interval_minutes", ui.intervalMinutes},
        {"daily_times", trim(ui.dailyTimes)}, {"watched_zip", trim(ui.watchedZip)},
        {"public_channel_id", trim(ui.publicChannel)},
        {"private_channel_id", trim(ui.privateChannel)},
        {"message_template", std::string(ui.messageTemplate)},
        {"format", formats[ui.format]}};
}

void loadConfig(App& a) {
    auto& ui = a.releaseAnnouncements;
    ui.config = releaseAnnouncementConfig(a.db, ui.projectId);
    ui.loaded = true;
    ui.error = ui.config.value("error", "");
    if (!ui.config.value("ok", false)) return;
    ui.revision = ui.config.value("revision", std::uint64_t{0});
    ui.enabled = ui.config.value("enabled", false);
    ui.publicRelease = ui.config.value("public_release", true);
    ui.monitorPublic = ui.config.value("monitor_public", false);
    ui.scheduleMode = ui.config.value("schedule_mode", "interval") == "daily" ? 1 : 0;
    ui.intervalMinutes = ui.config.value("interval_minutes", 30);
    copyBuf(ui.dailyTimes, sizeof(ui.dailyTimes), ui.config.value("daily_times", ""));
    copyBuf(ui.watchedZip, sizeof(ui.watchedZip), ui.config.value("watched_zip", ""));
    copyBuf(ui.publicChannel, sizeof(ui.publicChannel), ui.config.value("public_channel_id", ""));
    copyBuf(ui.privateChannel, sizeof(ui.privateChannel), ui.config.value("private_channel_id", ""));
    copyBuf(ui.messageTemplate, sizeof(ui.messageTemplate), ui.config.value("message_template", "[automated message]"));
    const std::string format = ui.config.value("format", "plain");
    ui.format = format == "embed" ? 1 : format == "codeblock" ? 2 : 0;
    ui.databaseChanges = -1;
}

void displayPayload(const nlohmann::json& payload) {
    const std::string content = payload.value("content", "");
    if (!content.empty()) ImGui::TextWrapped("%s", content.c_str());
    if (payload.contains("embeds") && payload["embeds"].is_array()) {
        for (const auto& embed : payload["embeds"]) {
            ImGui::TextColored(C_PURPLE, "%s", embed.value("title", "Release update").c_str());
            ImGui::TextWrapped("%s", embed.value("description", "").c_str());
        }
    }
}

void channelPicker(App& a, const char* label, char* buffer, size_t capacity) {
    std::string selected = buffer[0] ? buffer : "Choose channel";
    for (const auto& channel : a.channels)
        if (channel.channelId == buffer) selected = channel.name.empty() ? channel.channelId : channel.name;
    if (ImGui::BeginCombo(label, selected.c_str())) {
        for (const auto& channel : a.channels) {
            const std::string name = (channel.name.empty() ? channel.channelId : channel.name) +
                (channel.projectId == a.releaseAnnouncements.projectId ? " (assigned to project)" : "") +
                "##" + channel.channelId;
            if (ImGui::Selectable(name.c_str(), channel.channelId == buffer))
                copyBuf(buffer, capacity, channel.channelId);
        }
        ImGui::EndCombo();
    }
}
}

void drawReleaseAnnouncements(App& a) {
    if (!sectionHeader(a, "Release announcements", "release_announcements", false)) return;
    auto& ui = a.releaseAnnouncements;
    ImGui::TextWrapped("Keep using your Build, Prepare, and Push scripts. A connected Push script hands a verified GitHub release to DevHub for delivery here.");
    if (projectIdCombo(a, "Project##releaseannounce", &ui.projectId)) {
        ui.loaded = false;
        ui.preview = nullptr;
        ui.history = nullptr;
        ui.pendingRetry = nullptr;
    }
    if (ui.projectId <= 0) return;
    if (!ui.loaded) loadConfig(a);
    ImGui::TextColored(C_DIM, "Project ID for step 3: %lld", ui.projectId);
    if (ImGui::SmallButton("Copy step 3 connection settings")) {
        const std::string settings = nlohmann::json{{"project_id", ui.projectId}}.dump(2);
        ImGui::SetClipboardText(settings.c_str());
        toast(a, "save these settings as devhub-release.json next to the connected Push script");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("For a Push script with DevHub integration: save the copied JSON as devhub-release.json in its project folder. Existing scripts need the integration added once.");
    if (!ui.error.empty()) ImGui::TextWrapped("%s", ui.error.c_str());
    if (!ui.config.value("ok", false)) {
        if (ImGui::Button("Reload announcement settings")) loadConfig(a);
        return;
    }
    ImGui::Checkbox("Enable release announcements", &ui.enabled);
    ImGui::Checkbox("Public plugin / project", &ui.publicRelease);
    ImGui::TextWrapped("Select the channel where release announcements should appear. The connected bot posts them. The bot needs Send Messages, plus Embed Links for embeds or Attach Files for private release ZIPs.");

    if (ui.publicRelease) {
        ImGui::Checkbox("Schedule public plugin release checks", &ui.monitorPublic);
        if (ui.monitorPublic) {
            if (!ui.enabled) ImGui::TextWrapped("Checks are paused until you enable release announcements and save.");
            const char* modes[] = {"Repeat at an interval", "Specific times each day"};
            ImGui::Combo("Check schedule", &ui.scheduleMode, modes, 2);
            if (ui.scheduleMode == 0) {
                ImGui::InputInt("Interval in minutes (1-1440)", &ui.intervalMinutes);
                ImGui::TextWrapped("Checks start when the monitor starts or the schedule changes, then repeat while DevHub is running.");
            } else {
                ImGui::InputTextWithHint("Daily check times", "09:00, 13:30, 18:00", ui.dailyTimes, sizeof(ui.dailyTimes));
                ImGui::TextWrapped("Enter comma-separated 24-hour times in this PC's local time. Keep DevHub running for scheduled checks.");
            }
            for (const auto& project : a.projects) {
                if (project.id != ui.projectId) continue;
                ImGui::TextWrapped("Published manifest: %s", project.remoteUrl.empty() ? "(missing)" : project.remoteUrl.c_str());
                ImGui::TextWrapped("Manifest key: %s", project.remoteKey.empty() ? "(none)" : project.remoteKey.c_str());
                ImGui::TextWrapped("Fallback GitHub repository: %s", project.githubUrl.empty() ? "(none)" : project.githubUrl.c_str());
                break;
            }
            ImGui::TextWrapped("Set these sources in Edit project > Version tracking. The monitor reads AssemblyVersion from the published plugin manifest. For a list, set the key to the entry's InternalName or Name. It checks the public GitHub release from the manifest download link or the saved repository.");
            ImGui::TextWrapped("Prepare notes locally, then publish the file at the root of the repository's default branch. Start each section with Version 1.2.3 or ## v1.2.3 on its own line, followed by the notes. Use one section per stable version, newest first. Keep notes unfenced for Code block format.");
            ImGui::TextWrapped("The first qualifying release sets a silent baseline. For newer stable releases, notes come from the matching version in CHANGELOG.md or changelog.txt on GitHub's default branch. If both files are absent, DevHub uses the GitHub release body. A changelog without matching notes defers the post. Local files are never read by this check.");
        }
    }
    if (!ui.publicRelease) {
        ImGui::InputTextWithHint("Watch build ZIP", "dist/build.zip", ui.watchedZip, sizeof(ui.watchedZip));
        const auto* project = findProject(a, ui.projectId);
        const std::filesystem::path root(project ? widen(project->path) : std::wstring{});
        const auto relative = trim(ui.watchedZip);
        if (!root.is_absolute() || root.root_name().native().size() != 2) {
            ImGui::TextWrapped("Set a project directory with a drive letter in Edit project to see the full ZIP path.");
        } else if (!validWatchedZip(relative)) {
            ImGui::TextWrapped("Enter a relative ZIP path inside the project directory to see its full path.");
        } else {
            auto full = root / widen(relative.empty() ? "dist/build.zip" : relative);
            ImGui::TextWrapped("%s: %s", relative.empty() ? "Example full path" : "Full ZIP path",
                               narrow(full.make_preferred().native()).c_str());
        }
        ImGui::TextWrapped("Optional: enter one ZIP path relative to this project's directory. While announcements are enabled and DevHub is running, it checks every minute. The first complete ZIP is announced in the private channel; subsequent posts require changed contents. Clear the path and save to stop watching. For reliable builds, finish writing a temporary ZIP before renaming it into place.");
    }
    if (ui.publicRelease) {
        channelPicker(a, "Public channel", ui.publicChannel, sizeof(ui.publicChannel));
        ImGui::InputText("Public channel ID", ui.publicChannel, sizeof(ui.publicChannel));
    } else {
        channelPicker(a, "Private channel", ui.privateChannel, sizeof(ui.privateChannel));
        ImGui::InputText("Private channel ID", ui.privateChannel, sizeof(ui.privateChannel));
    }
    if (!ui.publicRelease) ImGui::TextWrapped("The bot attaches the verified ZIP to the private announcement. Bot uploads do not trigger Access Management pin rules.");
    ImGui::TextUnformatted("Message template");
    ImGui::InputTextMultiline("##release-template", ui.messageTemplate, sizeof(ui.messageTemplate), ImVec2(-1, 105));
    ImGui::TextWrapped("Include [automated message] once for the generated notes. Add your own role mention, link, and other text around it. Only role mentions written in this template can notify a role.");
    const char* formatLabels[] = {"Plain message", "Embed", "Code block"};
    ImGui::Combo("Update format", &ui.format, formatLabels, 3);
    if (ImGui::Button("Save announcement settings")) {
        auto result = saveReleaseAnnouncementConfig(a.db, ui.projectId, editedConfig(ui));
        if (result.value("ok", false)) {
            loadConfig(a);
            toast(a, "release announcement settings saved");
        } else toast(a, result.value("error", "could not save settings"), true);
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload##releaseannounce")) loadConfig(a);
    ImGui::SameLine();
    if (ImGui::Button("Preview format"))
        ui.preview = previewReleaseAnnouncement(editedConfig(ui), "- **Updated Release:** Your generated release notes appear here.", "Preview", "");
    if (ui.preview.is_object()) {
        if (!ui.preview.value("ok", false)) ImGui::TextWrapped("%s", ui.preview.value("error", "Preview unavailable").c_str());
        else if (ui.preview.contains("messages")) {
            ImGui::SeparatorText("Preview");
            for (const auto& message : ui.preview["messages"]) displayPayload(message);
        }
    }

    // No history/settings reload per frame. Check the shared connection's
    // in-memory change counter at most once per second while this is visible.
    if (ImGui::GetTime() >= ui.nextRefresh) {
        ui.nextRefresh = ImGui::GetTime() + 1.0;
        int changes = 0;
        { auto guard = a.db->guard(); changes = a.db->raw(guard.token()).getTotalChanges(); }
        if (changes != ui.databaseChanges) {
            ui.history = listReleaseAnnouncements(a.db, ui.projectId, 30);
            ui.databaseChanges = changes;
        }
    }
    ImGui::SeparatorText("Delivery history");
    if (ui.history.is_object() && !ui.history.value("ok", false))
        ImGui::TextWrapped("%s", ui.history.value("error", "History unavailable").c_str());
    if (ui.history.is_object() && ui.history.contains("events")) {
        for (const auto& event : ui.history["events"]) {
            const std::string releaseId = event.value("release_id", "");
            const std::string status = event.value("status", "");
            ImGui::PushID(releaseId.c_str());
            ImGui::Text("%s: %s", event.value("tag", "Release").c_str(), status.c_str());
            const std::string error = event.value("error", "");
            if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
            if (status == "failed" || status == "uncertain") {
                if (ImGui::SmallButton(status == "uncertain" ? "Review retry..." : "Retry Discord delivery")) {
                    if (status == "uncertain") ui.pendingRetry = event;
                    else {
                        auto result = retryReleaseAnnouncement(a.db, ui.projectId, releaseId, event.value("revision", std::uint64_t{0}));
                        toast(a, result.value("ok", false) ? "Discord delivery queued" : result.value("error", "Retry failed"), !result.value("ok", false));
                        ui.databaseChanges = -1;
                    }
                }
            }
            ImGui::PopID();
        }
    }
    if (ui.pendingRetry.is_object() && !ImGui::IsPopupOpen("Retry uncertain delivery?")) ImGui::OpenPopup("Retry uncertain delivery?");
    if (ImGui::BeginPopupModal("Retry uncertain delivery?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("Discord may already have accepted this update. Check the destination channel before retrying; another post could duplicate it. This retries Discord only.");
        if (ImGui::Button("I checked; retry Discord")) {
            auto result = retryReleaseAnnouncement(a.db, ui.projectId, ui.pendingRetry.value("release_id", ""), ui.pendingRetry.value("revision", std::uint64_t{0}), true);
            toast(a, result.value("ok", false) ? "Discord delivery queued" : result.value("error", "Retry failed"), !result.value("ok", false));
            ui.pendingRetry = nullptr;
            ui.databaseChanges = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel##uncertain")) { ui.pendingRetry = nullptr; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
}
}
