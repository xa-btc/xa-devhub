# XA DevHub

XA DevHub is a native Windows application that keeps software projects, tickets, Discord feedback, build commands, research, and AI handoffs in one place. Your project data stays in a folder you control, with no hosted account or telemetry.

**Platform:** 64-bit Windows 10 or newer. **License:** [AGPL-3.0-or-later](LICENSE).

**Start with the [complete DevHub guide on XA Docs](https://xadocs.com/devhub/)** for setup, everyday use, Discord integration, project pipelines, AI workflows, and backups.

## Screenshot examples

These mockups show the same six active tickets across three fictional projects.

### Dashboard

The **Open** column counts fixes (F), implementations (I), and other items (O) for each project. Select a project's fix or implementation count to open those tickets, or use its **Pipeline** buttons to run a configured command.

![Dashboard mockup showing Atlas Reader, Field Notes, and Harbor Maps with local versions, open ticket counts, and pipeline buttons](assets/screenshots/dashboard.png)

### Work Queue

The queue brings those six tickets into one sortable table. In this example, **F12 · Preserve tags on import** is blocked, has priority P4, and accounts for the overdue item on the dashboard. Choose **overdue** in the focus filter to find it, then select its title to open the ticket.

![Work Queue mockup showing six active tickets across three projects, including the blocked Field Notes import fix](assets/screenshots/work-queue.png)

## What you can do

On the Dashboard, choose **New section** to create a group, then **Move** beside a project to assign it. Select a section heading to collapse or expand it. Right-click a named section heading to rename it. To remove a project from a section, move it to **Unsectioned**. Text search shows matching projects across collapsed sections and preserves your saved layout when you clear the search.

- Track fixes, implementations, references, and notes. Search open or completed tickets, filter by priority, sort by completion date, and keep attachments and contributor credits with each ticket.
- Turn Discord feedback into project tickets and credit contributors. Use the inbox to approve assigned requests or dismiss pending requests in bulk.
- Browse Discord channels, forums, and threads by name or server order. Check recent messages on demand or automatically monitor new threads using their parent forum's project mapping.
- Compare local and public versions and run each project's saved Build, Prep, Release, and Version commands.
- Announce verified releases through the connected Discord bot and deliver ZIPs privately. Use **Discord > Access Management** to pin the latest matching ZIP in a channel, including uploads missed while DevHub was offline.
- Keep project knowledge, workflows, reports, and resumable AI handoffs together. Back up project data and export it as Markdown or JSON.

## Announce ZIPs from an external build

Under **Discord > Release announcements**, select the project, enable announcements, clear **Public plugin / project**, and choose the private channel. Enter the exact output path relative to the project folder in **Watch build ZIP** (for example, `dist/build.zip`) and save. DevHub checks once a minute while running and posts the first available ZIP, up to 24 MiB, using the message template. Later uploads require different file contents from the last confirmed upload for that project, path, and channel. Keep the output filename stable and have the builder rename its finished archive into place. Review failed or uncertain sends in delivery history before retrying. Clear the path to stop watching.

## Prepare notes for scheduled announcements

Prepare one section per stable version and publish the changelog at the root of the public repository's default branch. In **Edit project > Version tracking**, set the published manifest URL and, for an array, the entry's exact name or internal name. DevHub checks the manifest version against a published stable GitHub release. The first qualifying release sets a silent baseline.

DevHub reads `CHANGELOG.md` first and tries `changelog.txt` if the Markdown file is absent. A matching version heading starts the notes. The next version heading or Markdown level-two heading ends them. If neither file exists, DevHub uses the release body. A newer release with empty or missing matching notes waits for a later check. Keep headings on their own lines and use unfenced bullets for compatibility with all three announcement formats. Copy the [three-version changelog example](examples/changelog.txt) into your project's root to get started.

## Install and get started

Get started by [building from source](CONTRIBUTING.md) and following the [DevHub guide](https://xadocs.com/devhub/). Portable binary packages, when available, will appear under [GitHub Releases](https://github.com/xa-btc/xa-devhub/releases).

Use **Edit project** to set or clear aliases, Codex skills, pipeline commands, and Discord ticket visibility for that project. Upgrades preserve the settings already saved in your database.

To check a local version, select the project's local version file under **Edit project → Version tracking**. To stop published version checks, clear **published version url** and click **Save**.

Maintainers with the local regression suite can run `python "1. build.py" --tests`. Release packaging requires a receipt, which the wrapper writes only after a nonempty CTest run, the executable self-test, and the remaining build checks succeed.

To install a portable package:

1. Download the portable ZIP and its `SHA256SUMS.txt`, then verify the ZIP's SHA-256 against the published checksum.
2. Extract the entire ZIP to a writable folder, keeping every DLL beside `devhub.exe`.
3. Run `devhub.exe`, edit the starter **My Project** entry, and add your first ticket.
4. Follow the [DevHub guide](https://xadocs.com/devhub/) to configure the features you want.

If Windows reports a missing `MSVCP140.dll` or `VCRUNTIME140.dll`, install the [Microsoft Visual C++ 2015–2022 Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).

To update, close DevHub, back up the complete `data\` folder, and replace the application files while retaining your data. If you use a custom data directory, back up that directory instead. To uninstall, close DevHub, keep any data or exports you need, and delete the application folder.

## Companion AI skills

Get the DevHub skills from [XA Docs](https://xadocs.com/skills/) or download the [complete DevHub skills bundle](https://xadocs.com/downloads/devhub/xa-devhub-skills.zip). The website provides installation instructions, readable skill source, and individual downloads; this repository contains the application source.

The skills help agents register projects, create and organize tickets, check implementations, maintain knowledge, coordinate development, and prepare reports through DevHub's authenticated local API. See the [guide](https://xadocs.com/devhub/) for choosing and using them.

## Build from source

You need Visual Studio 2022 with **Desktop development with C++**, CMake 3.20 or newer, Python 3, Git, and vcpkg. Follow [CONTRIBUTING.md](CONTRIBUTING.md) for an isolated contributor build and validation steps.

For a production checkout, run `python "1. build.py"` from the project root. The wrapper backs up the data and can stop and restart the running DevHub instance. Run `.\build\Release\devhub.exe --selftest` to verify the executable.

## Your data

DevHub stores project data beside the executable in `data\` by default. Keep this folder private and back up attachment folders with the database. Portable exports can contain project text and contributor details even when secret settings are omitted; review them before sharing. Read [PRIVACY.md](PRIVACY.md) for the full data policy.

## Contributing and security

- [Contributing](CONTRIBUTING.md): development setup and pull-request guidance.
- [Security policy](SECURITY.md): how to report vulnerabilities privately.
- [Changelog](CHANGELOG.md): public-facing change history.
- [License](LICENSE), [project notice](NOTICE), and [third-party notices](THIRD_PARTY_NOTICES.md): distribution terms and attribution.
