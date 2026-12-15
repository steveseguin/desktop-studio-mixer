# Desktop Studio automation and workspace preferences

Desktop Studio includes a local mixer API, a JSON CLI and a [native MCP server](#mcp).
They control the same mixer and isolated workers as the UI. Control is off by
default. Enabling it leaves publishing and recording unchanged.

## CLI and windowless operation

Node.js 22+ is required only for the optional `tools/mcp/studio-cli.mjs`, `studio.cmd`
and legacy `studio-mcp.mjs` launcher. The app and native MCP server run without
Node.js or npm.

PowerShell, using an independent show:

```powershell
$studio = 'C:\path\to\desktop-studio-portable'
$cli = "$studio\tools\mcp\studio-cli.mjs"
$session = node $cli launch --headless --show 'C:\shows\automation.mixer.json' | ConvertFrom-Json
$discovery = $session.discovery
node $cli --discovery $discovery status
node $cli --discovery $discovery status --resource health
node $cli --discovery $discovery schema
'{"command":"scene.add","name":"Intro","background":"#183657"}' |
  node $cli --discovery $discovery command --stdin
node $cli --discovery $discovery screenshot program --out 'C:\shows\program.png'
node $cli --discovery $discovery quit
```

In 0.7.3, `status` includes `monitor.devices` with stable endpoint IDs and
availability. `monitor.set` accepts `device`, `gain` (0–1), `enabled`, and
`refresh`. A refresh is asynchronous; wait for `monitor.refreshing` to become
false before selecting a newly connected output. It changes headphone Listen
output, not Program audio. Monitoring starts disabled on each launch. The MCP
tool is `desktop_studio_monitor_set`.

`launch` defaults to windowless; `--gui` opens the window. Processes keep running
after CLI/MCP disconnect. Quit explicitly to finalize recording and stop output.
A show lock prevents concurrent autosaves to the same show; use separate `--show`
paths for multiple instances. An explicit show also keeps output configuration
separate from saved GUI output profiles. Theme/language preferences are user-wide.

Direct native launch:

```powershell
.\desktop-studio.exe --studio-headless --studio-show=C:\shows\automation.mixer.json --local-control-discovery=C:\shows\control.json
```

`--studio-headless` runs indefinitely without a main window or tray icon. It still
uses Windows, Qt and the GPU drivers: windowless operation in a Windows user
session, not a Windows service or a promise of capture on locked/logged-out
desktops. The inherited `--headless` capture mode is separate; don't combine them.

Version 0.8 adds `guest.invite` and `guest.set` for creating private invitations,
admission/backstage and return selection. These commands return a private invite
URL; keep it out of public logs. Normal state continues to omit credentials.
`production.set` explicitly sets private break, all-microphone mute, private
talkback and the master guest-return switch. A private break produces a silent
slate on Program while admitted guests retain their conversation.

`audio.set` adds `programAudio` and `channelMode` (0 stereo, 1 averaged mono,
2 left to both, 3 right to both). `source.add`/`source.update` add `browserWidth`
and `browserHeight`. `media.set` adds `restartOnTake`; source state includes
`positionMs`/`durationMs`. `record.export` accepts an existing absolute MKV
`input` and a new absolute MP4 `path`; poll `recording.exporting` and
`recording.export_status`. Export is isolated, preserves the original and does
not re-encode. The packaged CLI/MCP tools discover these additions from schema.

Version 0.9 adds `media.set.seekMs` (nonnegative integer milliseconds), including
paused picture cueing. `record.start` accepts optional unique `audioSources`
(up to 16 IDs) and `isoSources` (up to four video-source IDs); omitting them uses
the show's saved recording selections, while empty arrays request Program only.
Named audio tracks obey the source's privacy/mute controls and are pre-master.
Separate recordings stay active off-screen; see the README for routing details.
`recording.active`/`busy` aggregate all recordings; `program_active` identifies
Program alone. `audio_sources` and `separate_videos` identify the frozen recording
plan, including each source file's path, status and active/busy flags.

The experimental six-input mode adds `inputChannels:6` to `source.add` and
`source.update` for microphone or media sources; the default is `2`. Changes
reconnect the source and are rejected while recording. Source state reports
`inputChannels`, `receivedChannels` and `inputStatus`. Read
`recording.audio_choices` for available selection IDs: a normal source choice
has `input:0`, and its six individual choices have `input:1` through `6`.
Pass the desired choice IDs in `record.start.audioSources`; these use the same
16-track allowance. See [six-channel input](mixer-six-channel-input.md) for
format requirements and signal routing. The six individual choices preserve
input identity independently of the source's stereo `channelMode` setting.

`show.saveAs` saves and activates an absolute `.mixer.json` path. `show.open` adds
`activate:true` for the same active-project behavior as the visible Open command;
without it, the original import-into-workspace behavior is retained. `show.collect`
takes a new absolute folder under an existing parent and copies local image/media
assets asynchronously; poll `show_collection.busy` and `status`. `show.relink`
takes an existing absolute folder and returns the number of missing local assets
relinked by exact filename. `project_path` reports the active autosave target.
Another Studio instance cannot save over an active project. Collection is a
snapshot and does not switch the active file.

SRT accepts `?mode=caller` (default) or `?mode=listener`; rendezvous is rejected.
`browser_resource_budget` reports whether the shared browser job is active, its
CPU allowance in logical cores and its committed-memory limit/peak in MiB.

`local.set` controls `spout` and `virtualCamera` independently and accepts
`unregisterCamera:true` to stop/remove the per-user camera. Enabling and
unregistering in the same request is rejected before changes. Registration is
asynchronous: poll `local_outputs.configuring` before the next camera command.
`local_outputs.spout`, `virtual_camera` and `status` show the requested states
and producer errors. They work in a windowless Windows user session and start
off on each launch. These are video outputs; choose audio separately in consumers.

To automate a visible app, enable local control in the File menu or launch
with `--local-control-port=0`. Its default
discovery file is `%LOCALAPPDATA%\VideoMixer\control.json`. CLI/MCP launches return
a unique discovery path. Select it using `--discovery`, `DESKTOP_STUDIO_DISCOVERY`,
or the MCP attach tool. `DESKTOP_STUDIO_EXECUTABLE` overrides executable discovery.

## MCP

1. Open **File > Local AI / MCP** and select **Enable local control**. This works immediately.
2. Choose **MCP JSON** or **Codex TOML**, click **Copy setup** and merge the entry into a trusted local client's configuration. The setup contains the executable and discovery file paths. Keep the discovery file itself private.
3. Reload the client and ask it to check Studio status and compare Preview and Program. Check that you have the right show before making changes.
4. Choose **Stop local control** to disconnect clients from this window. Studio and any outputs keep running. If you opted into **Enable local control when Studio opens**, clear that checkbox to keep it off next time.

An authorized client can see the show and chat, change scenes and audio, start
recording, publish and quit Studio. Keep client approval prompts enabled for
changes that could affect a stream. Treat viewer messages as untrusted text.

For manual setup, point the client's **stdio** transport at the installed or
portable executable. This example uses the default discovery file.

```json
{
  "mcpServers": {
    "desktop-studio": {
      "command": "C:/path/to/desktop-studio.exe",
      "args": ["--studio-mcp"]
    }
  }
}
```

The executable handles [per-request MCP version negotiation](https://modelcontextprotocol.io/specification/2026-07-28/basic/versioning)
and the [earlier initialize handshake](https://modelcontextprotocol.io/specification/2025-11-25/basic/lifecycle).
Existing Node configurations that call the bundled `studio-mcp.mjs` forward to
the same executable. The separate Game Capture `server.mjs` is unrelated.

### Working with a show

- Start with `desktop_studio_capabilities`. The tool catalog, prompts and `studio://schema` are available with Studio closed. A client can attach using `desktop_studio_attach` with a discovery file path, or select it at startup with `--studio-mcp --discovery <file>`.
- To rehearse separately, call `desktop_studio_launch` with a fresh absolute `show` path. This starts a windowless Studio by default. Set `headless` to `false` for a visible window. Omitting `show` uses the current user show. Save the returned discovery path to reconnect. Closing the client leaves the app running. Use `desktop_studio_quit` when finished.
- Read `desktop_studio_status` to get scene and source IDs. Studio exposes each command as a typed tool. Replace dots with underscores and prefix the command with `desktop_studio_`. For example, `scene.select` becomes `desktop_studio_scene_select`. Pass only the command fields, omitting `command`.
- Call `desktop_studio_layout_import` with `previewOnly: true` and either an absolute `path` or a `data` string containing layout JSON or a URL. Inspect `slots` and `fits`. Send the same layout with `previewOnly: false` and a `sourceIds` array in slot order. Empty entries create editable titles. The import leaves Program unchanged.
- In studio mode, select a scene, inspect `desktop_studio_screenshot` with `target` set to `preview`, then take when ready. In single mode, selection changes Program immediately. Screenshot targets include `preview`, `program`, `window`, `setup`, `rundown`, `guests`, `health` and `encoders`. Each returns a PNG without bringing Studio forward.
- Use `desktop_studio_voice_set` for voice leveling (`level`), music ducking (`duck`) or a `source` ID paired with `role` set to `auto`, `voice` or `background`.
- Use `desktop_studio_wait_for` with a `condition` such as `chat.ready`, `chat.shown`, `recording.started`, `recording.idle`, `export.idle` or `output.live`. It returns the current status. Check the reported outcome after an operation becomes idle. The default wait is 10 seconds and `timeoutMs` accepts 100 to 25000.

Read JSON resources under `studio://` for `schema`, `state`, `scenes`, `sources`, `recording`, `output`, `replay`, `chat`, `preflight`, `rundown`, `health` and `encoders`.
For frequent updates, poll a single resource. For example, `studio://health` reports `fps`, `video_kbps`, drops, reconnects and live destinations. Frame rate and bitrate are zero off air. Use `studio://state` when you need several sections from the same point in time.

Clients that support prompts can use `preflight`, `review_scene` and `rehearse`.

### Checking and running a show

- Read `studio://preflight` for advisory issues and inspect Program before going live. Source warnings include the affected source when available.
- Call `desktop_studio_encoder_compare` with streaming, recording and replay stopped. Read `studio://encoders` until `busy` clears. Review the two starts per encoder and the concurrent recording pairs. Comparison never changes settings. Use `desktop_studio_encoder_cancel` to stop early. Compare again after a format or stream bitrate change.
- Use `desktop_studio_rundown_set` to replace the show’s plan. Supply up to 128 entries. Replace the sample ID below with an existing scene ID. Durations are 1 to 86400 seconds. Send an empty list to clear the plan.

```json
{"items":[{"scene":"opening","title":"Welcome","seconds":90}]}
```

- In Studio mode, call `desktop_studio_rundown_stage` with `{"index":0}` to preview the first segment. Inspect Preview and call `desktop_studio_scene_take` when ready. Read `studio://rundown` for zero-based `current` and `staged` indexes. A value of -1 means none. Negative `remaining_seconds` indicates overtime. A scene change always requires an operator action.
- Monitor `studio://health` during output. A reconnecting RTMP destination retries automatically. For a failed writer, resolve the reported issue, call `desktop_studio_output_destination` with `{"index":2,"enabled":true}` for the second feed, then verify both destinations are live. Destination indexes start at 1.

The following options are available in 0.10.0.

- Set `workspace.set` field `monitorRate` to `auto`, `reduced` or `full`. Read `studio://health` for `render_fps`, `monitor_policy`, `monitors_reduced` and `monitor_fps_limit`.
- Check `guest_video` in `studio://sources`. An invited guest reports a state such as `waiting`, `receiving` or `interrupted`. Width, height, fps and playback drops are sampled about every two seconds. Use `guest.set` for admission, `source.reconnect` for an explicit reload, and screenshot target `guests` for the operator panel.
- Read `studio://recording` for `estimated_kbps`, `available_bytes` and `remaining_seconds_estimate` during recording. The estimate includes separate video and audio tracks. A value of -1 for space or remaining time means unavailable.

### Rehearsing a show

- Call `desktop_studio_scene_duplicate` with a scene `id` and optional `name`.
  The selected copy has independent layers that share the original sources.
  In Studio mode the copy stays in Preview until Take. Single mode takes it live.
  Removing a different scene keeps the current selection.
- Use `desktop_studio_layer_remove` with `source` and optional `scene` to remove
  an unlocked placement. Other placements and the source remain. Editing the
  source itself affects all scenes using it, including Program. Read
  `selected_source` from status or `studio://sources` for the current editor
  selection. It is empty without a selection and `comments` for the Comments row.
- Read `program_name`, `program_background` and `program_layers` from status
  or `studio://scenes` to inspect the last Take even if Preview has since
  changed or the scene has been deleted. Status also reports `guest_returns`.
- To wait for a renderable source picture, call `desktop_studio_wait_for` with
  `{"condition":"source.frame","source":"<source ID>"}`. This checks
  `has_frame`, including for static images. It does not guarantee motion or
  visibility in a scene. For replay, enable the buffer first and use
  `{"condition":"replay.buffered","seconds":5,"timeoutMs":15000}`.
  The default minimum is one second. The timeout still applies while filling.
- Use `desktop_studio_chat_layer_set` with `{"x":0.5,"y":0.5,"w":0.5,"h":0.5}`
  for the bottom right quarter of Program. The setting applies across scenes.
  Use `{"x":0,"y":0,"w":1,"h":1,"enabled":true}` to restore full size.

### Keeping Studio in the background

For an existing desktop session, enable **File > Local AI / MCP** once and
connect to that session. Minimizing or hiding Studio in the tray keeps local
control running. No restore or keyboard input is needed. For a separate
desktop session, pass a fresh show path and a window state to
`desktop_studio_launch`.

```json
{"show":"C:\\shows\\rehearsal.mixer.json","windowState":"tray"}
```

Use `desktop_studio_window_set` with e.g. `{"state":"minimized"}` to move an
attached desktop session between these states. Recording and output continue. Optionally supply both `width` and `height` in logical pixels on `window.set`. Read `window.width`, `window.height` and `window.scale` for the resulting size and scaling factor.

| State | Effect |
|---|---|
| `tray` | Hide the main window. Requires a working system tray icon. |
| `minimized` | Keep Studio minimized on the taskbar. |
| `background` | Show Studio behind other windows without requesting focus. |

Read `desktop_studio_status` and check `window.state`, `window.active`,
`window.visible`, `window.minimized` and `window.tray_icon`. A minimized window
is still visible to Qt. A focused Studio reports `active`. The `window`
screenshot target renders Studio itself, including current Preview and
Program, even while hidden. It does not capture other applications.

For a `setup` or `health` screenshot, pass `expand_warnings: true` to show the scrollable warning list. The CLI equivalent is `screenshot setup --expand-warnings --out checks.png`. This affects only that snapshot. Read `studio://preflight` and `studio://health` to include items outside the visible area.

Omitting both launch options keeps the default `headless` session windowless
for its lifetime. Do not combine `headless: true` with `windowState`.
For direct desktop launch, use `--studio-window=tray`, `--studio-window=minimized`
or `--studio-window=background`. These flags alone do not enable local control.

### Verifying a package

From `native-qt/tools/mcp` in the source checkout, run `npm ci --ignore-scripts`
to install the SDK for development. Run
`node studio-native-e2e.mjs <portable-folder> <new-report-folder>` to exercise
an isolated show, layout import, practice chat, recording, reconnect and local
Program output. The workflow decodes the resulting media with bundled FFmpeg.
Append `--tray` to start in the tray, minimize during recording, reconnect
and return to the tray.

For Windows focus and media checks, run these from `native-qt` with Pillow,
NumPy, psutil and pywin32 installed. Use a new report directory per run.

```powershell
python e2e/mixer-mcp-resources-e2e.py --package $studio --report C:\qa\resources --benchmark
python e2e/mixer-mcp-operator-e2e.py --package $studio --report C:\qa\operator --window-state tray --encoders
python e2e/mixer-mcp-rehearsal-e2e.py --package $studio --report C:\qa\rehearsal
python e2e/mixer-mcp-background-e2e.py --package $studio --report C:\qa\background
python e2e/mixer-chat-recording-e2e.py --package $studio --report C:\qa\record --window-state minimized
```

The resources workflow compares individual resources with full state, inspects a 24-slot layout, then polls counters during recording and decodes the video and audio. Add `--benchmark` for latency and CPU measurements or `--cli` to also exercise the packaged Node CLI.

The operator workflow checks staging, overtime, save and reload, stalled media and recovery. The optional `--encoders` flag adds a 1080p60 comparison and cancellation. With MediaMTX available, the native `mixer-dual-rtmp-e2e.py` workflow accepts `STUDIO_PAIR_WRITER_FAILURE=1` to exercise manual retry on a disposable copy of the package.

The rehearsal checks scene editing, show portability, comments and replay.
The background workflow checks Windows visibility and foreground events across
all four launch modes. The recording workflow records moving video with practice chat
on the CPU and GPU renderers. It defaults to `headless` and also accepts
`tray`, `minimized` or `background`. All three control Studio via native MCP.

For dual RTMP failover checks, run `python e2e/mixer-dual-rtmp-e2e.py`
with `--package`, a fresh `--report` and `--mediamtx` pointing to the local
MediaMTX executable. Two loopback receivers run on private ports. The default
uses headless MCP. Set `STUDIO_PAIR_WINDOW=tray` to watch for focus changes
in tray mode. Use `STUDIO_PAIR_GUI=1` for interactive controls or
`STUDIO_PAIR_HTTP=1` for the older CLI and HTTP workflow.

For a longer session, `mixer-live-endurance-e2e.py` uses the same package, report and MediaMTX arguments plus Python Playwright and Edge. It connects two synthetic VDO.Ninja guests, features a practice comment, records, saves a replay and recovers a local receiver. Studio runs in the tray through MCP by default. Set `STUDIO_SOAK_SECONDS=70` for a short run. The default is two hours. Check the finished files with `mixer-verify-timeline.py` using the same package and report.

## HTTP contract

The private discovery file contains port, PID and bearer token. Authenticate with
`Authorization: Bearer <token>` against its `http://127.0.0.1:<port>` address.
`GET /health` is the only unauthenticated endpoint.

| Route | Purpose |
|---|---|
| `GET /studio/schema` | Versioned JSON command/screenshot schemas |
| `GET /studio/state` | Stable IDs, scenes, layers, source/audio and output state |
| `GET /studio/state?resource=recording` | Only the recording section, under the original `recording` key |
| `POST /studio/command` | Command object, e.g. `{"command":"record.stop"}` |
| `POST /studio/screenshot` | `{"target":"program","max_width":1280}` → PNG base64 and dimensions |
| `GET /sources/cameras`, `/windows`, `/spout`, `/audio-inputs` | Available device IDs; each path starts `/sources/` |
| `POST /commands` | Inherited lifecycle commands including `{"command":"quit"}` |

The `resource` query accepts the state resource names listed under MCP. Use `/studio/schema` for the command contract. A filtered response retains its top-level keys. For example, `resource=sources` includes both `sources` and `selected_source`. Older apps may return full state.

Unknown fields, commands and wrong JSON types are rejected before side effects.
Errors have non-success HTTP status and an `error` string. CLI errors exit nonzero.
Use `command --file request.json` or `command --stdin` to avoid shell escaping and
credentials in command history. The live schema describes exact fields and limits.

| Commands | Operations |
|---|---|
| `scene.add/duplicate/select/rename/remove/background/take` | Scenes and cut/fade transitions |
| `source.add/update/remove/reconnect` | Capture, browser, media, image, title and color sources |
| `layer.set/order/remove` | Normalized geometry, crop, visibility, opacity, lock, fit and order |
| `audio.set` | Gain, mute, on-air and channel routing, monitoring, delay, effects and master gain |
| `guest.invite/set` | Private invitations, admission/backstage and guest returns |
| `production.set` | Private break, all-microphone mute, talkback and guest-return switch |
| `media.set` | Pause, seek, loop, restart and restart when entering Program |
| `canvas.set` | Resolution/frame-rate preset and CPU/GPU compositor |
| `local.set` | Isolated Spout/virtual-camera producers and per-user camera registration |
| `record.tracks` | Save both recording source lists with the current show while recording is stopped |
| `record.rehearse` | Record ten seconds to a new MKV, optionally including the saved tracks |
| `record.start/stop` | Program MKV with optional named audio tracks and separate source MKVs |
| `record.encoder` | Choose `mode` for Program recording and replay for the session. Use `auto`, `nvenc`, `qsv`, `amf` or `software` while both are stopped |
| `replay.set` | Set `enabled` and optionally `seconds` (15, 30 or 60). Enabling with practice chat requires `acknowledgePractice` |
| `replay.save` | Write current Program history asynchronously to a new absolute MKV `path`. Check `replay.saving`, `replay.status` and the resulting file |
| `record.export` | Remux a completed MKV to a new MP4 |
| `output.configure/start/stop` | VDO.Ninja, RTMP/RTMPS, RTSP TCP/UDP, SRT caller/listener, WHIP, or file output |
| `show.save/saveAs/open` | Snapshot export, active Save As, or load an absolute `.mixer.json` path |
| `show.collect/relink` | Copy assets into a new folder or relink missing local assets |
| `workspace.set` | `mode` is `single` or `studio`. The independent `layout` accepts `simple`, `balanced` (Studio), `advanced`, `podcast` or `production` |
| `preferences.set` | Theme and next-launch language |

For RTSP, use protocol `rtsp` (TCP), `rtspt` (TCP alias), or `rtsp-udp`, with the server's publishing URL in `url`. RTSP authentication goes in the URL; a nonempty `credential` is rejected. See [RTSP and VRChat](rtsp-vrchat-output.md).

For WHIP, `output.configure` also accepts `whip_history_ms` (250-3000,
default 1500), `whip_playout_ms` (0-1000, default 500; 0 uses receiver timing),
and `whip_audio_red` (boolean, default true). Configuration describes a complete
destination: omitted recovery fields take these defaults. The same controls
appear in Output settings > Advanced and persist in output profiles.

`state.output` reports `video_nack`, `video_pli`, `video_rtx`, `audio_red`,
`video_playout_ms`, `retransmitted_packets`, and `repair_cache_misses`.
Negotiated values appear after connection feedback is sampled. The requested
values are `whip_history_ms`, `whip_playout_ms`, and `whip_audio_red_requested`.
Counters belong to the current WebRTC connection and reset on reconnect;
retransmitted packets are not proof of successful receiver repair. A zero
`video_playout_ms` means no negotiated hint, not zero network latency.
See [publishing recovery](../README.md#publishing-recovery) for mechanisms,
bandwidth costs, receiver dependencies and FEC limitations.

Source locators/URLs and output credentials are omitted from state. Show exports
contain private source/invitation URLs. Source changes affect all scenes using it.
In Studio mode, take sources off Program before deleting them. Scene selection
goes live immediately in single-canvas mode and stages Preview in Studio mode.
Theme/layout changes don't take scenes live.

`canvas.set` keeps its original preset IDs: 0=1280x720/30, 1=1920x1080/30,
2=1920x1080/60, 3=1280x720/60, 4=1080x1920/30. Version 0.7.4 adds
5=720x1280/30, 6=720x1280/60 and 7=1080x1920/60. Recording and streaming
use the selected canvas. Stop every output, including guest returns, before
changing it. `show.save` exports a snapshot; it does not switch the autosave
workspace. Local assets under the exported show's directory use relative paths.

`state.system` contains `cpu_percent`, `memory_percent`, `memory_used_bytes` and
`memory_total_bytes`, refreshed once per second independently of publishing.
CPU measures the whole machine (0–100%), including other applications. Before
the first sample, this object can be empty. `state.canvas.active_renderer`
reports `pending`, `passthrough`, `cpu` or `gpu`; `renderer_error` explains a GPU
composition fallback. `output.state=error` also covers a rejected encoder start.

Start/stop operations are asynchronous. Poll `output.state`, `output.live`, packet
counters and `recording.status`; acceptance is not proof of receiver playback.
`output.active` includes reconnecting sessions. Wait for `recording.busy=false`
before opening a recording. Recording and CLI screenshot files are never
overwritten. Without `activate:true`, `show.open` loads into the current session
and retains its autosave target. `show.save` exports to an explicit path without
changing that target.

`recording.duration_ms` counts Program video time from the first accepted
picture through the end of the latest picture. It stays at zero while the
encoder starts. Read the final value after `recording.busy` clears and check
`recording.status` for any write failure. The cumulative `recording.dropped_frames`
includes pictures replaced before the encoder took its first input. Subtract
`recording.startup_replaced_frames` to match the drop count in Health.
`recording.repeated_frames` counts recording slots that reused the last picture.

To prepare a private rehearsal, inspect `studio://recording`. The lists
`configured_audio_sources` and `configured_iso_sources` are the show's saved
choices. To change them use `desktop_studio_record_tracks` with both
`audioSources` and `isoSources`. Empty lists clear the selections. Regular
recordings inherit these defaults, and one-off overrides leave them intact.

With publishing, local outputs, guest returns, recording and replay off, use
`desktop_studio_record_rehearse` with a new absolute MKV `path`. Program
is always recorded. Set `includeShowTracks` to true only if the operator
also wants the saved tracks, including any off-screen sources. Practice
comments still require `acknowledgePractice`. Studio stops all writers after
about ten seconds of Program video even if the client disconnects. Use
`record.stop` to end early. For automatic completion, allow 25000 ms for
`recording.idle` after startup. Check the duration and each separate video's
`saved` flag. A short file can indicate an early stop or a stalled encoder.

After starting a recording, wait for `recording.started`. Studio checks for
encoded video and a nonempty Program file. If the writer fails, the wait
returns the recorder error. After stopping, wait for `recording.idle` and
check `recording.program_failed`, `status` and the individual `separate_videos`
before using the files.

After an interruption, reopen the same show. Read `recording` from
`desktop_studio_status` or `studio://recording`. The show's `last_path` is its
last Program MKV, which may still be recording. The `recovery_pending` list
matches the recovery banner and excludes active writers. Use
`desktop_studio_record_export` with an `input` from that list and a new
absolute `path` ending in `.mp4`. Export one file at a time.

Wait for `export.idle`, then read `recording.export_state` (`idle`, `exporting`,
`succeeded` or `failed`), `export_path` and `export_status`. An interrupted
file may have only part of the original content. Check the copy before
archiving the MKV. Successful export clears the corresponding recovery
entry. A failed export keeps the entry and the original file for retry.

Screenshots capture Program, Preview, Setup or the app's widget tree without
OS desktop capture. Target `setup` renders a fresh read-only view with the
show's track options and rehearsal progress. It leaves the dialog closed
and does not reflect unsaved selections in an open dialog. Program includes transitions without editing handles. Hidden canvases
refresh on demand. Width is bounded to 160–3840 pixels (default 1280), with one
request per 200 ms. Wait for the current screenshot response before requesting
another. Studio captures the current picture on the UI thread, then resizes and
encodes the PNG in the background. Window screenshots may contain visible
production information.

The server is loopback-only and token-protected, exposes no CORS opt-in, and rejects
browser-originated requests even with a token. Browser sources have no automation
bridge or discovery credentials. Authenticated local tools are trusted to change
the show, capture configured devices, write explicit show/recording paths and
publish to configured destinations. Don't forward the port or share discovery
files with websites or other users.

Camera and microphone listing runs outside the rendering thread. Concurrent
queries share an in-flight device scan, without returning a stale cached list.
Clients can disconnect while a scan is pending; no background polling is needed
unless the client wants to watch device availability.

## Accessibility, themes and languages

The default stylesheet, control geometry and existing focus indicators are
preserved. Accessibility adds descriptive names, label relationships, per-track
labels, keyboard-operable numeric layout controls and status announcements. VU
meters expose read-only dBFS values and clipping descriptions through Windows UI
Automation as indicators, without progress events on every frame. Ctrl+Shift+L
announces the selected audio track's current level, or Master if no audio track
is selected. Recording status changes and source-dialog validation errors are
announced without changing focus or the default styling.
Scene navigation supports the keyboard and Ctrl+1–9. Ctrl+Enter takes Preview,
Ctrl+Z/Ctrl+Y undo/redo, and Ctrl+Shift+M mutes the selected source. This is not a
completed assistive-technology conformance audit.

**Appearance** offers Original, Graphite, Rose, Neon and Warm sand. Layout choices
are Balanced, Simple, Podcast (larger audio mixer) and Production (larger source
panel). All retain bordered scrolling and all controls. These change the operator
workspace, not the broadcast design.

**Language**, next to View, offers English, Español and Français. Changes apply
at next launch to avoid rebuilding a live production. Spanish/French cover core
menus and mixer controls; advanced dialogs, technical diagnostics and some
status/help messages fall back to English. User names and API identifiers are
never translated. Catalogs are `native-qt/resources/studio-es.json` and
`studio-fr.json`.

For direct MPEG-TS output, `output.configure` accepts `protocol: "udp"` with `udp://host:port`, or `protocol: "rist"` with `rist://host:port`. RIST uses Main profile; `latency_ms` sets the recovery buffer. Unsupported `credential` values are rejected for these transports. Fresh launches use 4000 kbps video; `bitrate_kbps` explicitly selects a custom rate. Independent `record.start` keeps its separate recording quality.

## Built-in chat

All commands use `/studio/command` and appear in `/studio/schema`. Channel settings are app-level, independent of show files. `chat.status` returns `available`, `ready`, `problem`, channels with real connection status, practice, displayed/pending counts, selected ID, pending show token, on-air comment, `on_screen`, `hidden_by_private_break`, timer and show-level layer settings. The full Studio state includes the same object as `chat`.

`oversized_messages` counts capture envelopes or comments rejected by size limits during the current chat worker session. A nonzero count also shows a warning in the Chat panel. It resets when the worker restarts; it is not a count of every possible delivery failure. This warning does not make the engine unavailable or cancel Show.

| Command | Fields | Result |
| --- | --- | --- |
| `chat.status` | none | Current state; `problem` describes engine/settings failures without failing the status request. |
| `chat.channel.add` | `input` | Detected channel and stable channel ID; persists only after a successful settings save. |
| `chat.channel.remove` | `id` | Removes the saved channel and its capture page. |
| `chat.practice.set` | `enabled`, optional `acknowledgeOutput` | Pretend capture on/off. When output is active, enabling requires explicit acknowledgement. |
| `chat.messages` | none | Bounded displayed `messages` with stable run-local IDs and `pending` count. |
| `chat.layer.set` | `enabled`, `x`, `y`, `w`, `h` | Patch the Comments layer using normalized coordinates. The rectangle must fit the canvas. |
| `chat.select` | optional `id` | Private preview; freezes incoming rows. Missing or empty ID deselects and releases the list. |
| `chat.show` | optional `id`, `style` (`bar`, `bubble`, `big`) | Queues an approved comment. Returns `pending:true` and a token, not a visibility claim. |
| `chat.hide` | none | Clears composition immediately, including pending shows. |
| `chat.keep` | optional `enabled` (default true) | Keeps the current comment; false starts a fresh ten-second timer. |
| `chat.inject` | `message: {chatname, chatmessage, hasDonation?, membership?}` | Practice-only capture submission through unmodified SSN. Returns pending; find the processed comment in `chat.messages`. |

After Show, poll `chat.status.on_screen`. It becomes true only after acknowledged overlay rendering, frame transfer and Studio composition. During Private break it is false while `hidden_by_private_break` is true. `remaining_ms` pauses during Private break. A scene change/Take preserves Comments. Opening a show clears its on-air comment while loading its style/position.

While practice is enabled, automation `record.start` and `output.start` require `acknowledgePractice:true`. Rejection is deliberate: pretend comments really reach these outputs. Production commands remain read-only with respect to the platform chats; no reply/input automation exists.

Run the packaged workflow from the repository root with Node 22+:

```powershell
$env:npm_config_cache = "$PWD/native-qt/build-chat/npm-cache"
./native-qt/build-mixer.ps1 -BuildDirectory build-chat -Package
./native-qt/tools/run-chat-gates.ps1
node ./native-qt/tools/chat-packaged-workflow.mjs
```

The workflow creates a new `native-qt/build-chat/workflows/<timestamp>/` folder, saves results and Program screenshots, and closes only the instance it launched. Browser startup failure is a failure, not a skipped/passed workflow. For interactive review, launch a fresh isolated instance:

```powershell
$run = "$PWD/native-qt/build-chat/manual-" + (Get-Date -Format yyyyMMdd-HHmmss)
New-Item -ItemType Directory -Path $run | Out-Null
$env:VIDEO_MIXER_DATA_DIR = $run
& ./native-qt/dist/desktop-studio-portable/desktop-studio.exe "--studio-show=$run/show.mixer.json" --local-control-port=0 "--local-control-discovery=$run/control.json"
```

In another terminal, use `node native-qt/tools/mcp/studio-cli.mjs --discovery <run>/control.json command --stdin` and pipe a JSON object to it. For example:

```powershell
'{"command":"chat.practice.set","enabled":true}' | node native-qt/tools/mcp/studio-cli.mjs --discovery "$run/control.json" command --stdin
'{"command":"chat.status"}' | node native-qt/tools/mcp/studio-cli.mjs --discovery "$run/control.json" command --stdin
```

`chat.status.resources` reports the whole chat job’s private commit, CPU usage/limit, process counts and recovery flag. `chat.status.timing` separates startup, worker render/snapshot/decode/frame transfer, Studio frame receipt and composition. CPU percent uses the whole-machine convention; compare `measured_processes` with `processes` when interpreting memory. See mixer-technical.md for fields and budgets.
