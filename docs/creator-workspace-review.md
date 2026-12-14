# Desktop Studio workspace review

## The laptop problem

With the Interview template and practice chat open at 1366 × 768, the original command bar wrapped to a second row. The window scrolled in two directions and the operator could barely reach a source. These are captures of the Windows application using a private show.

| Before | Studio with compact controls |
| --- | --- |
| [![Two rows of controls and a clipped work area](images/creator-review/before.png)](images/creator-review/before.png) | [![Single row with tabbed inspectors](images/creator-review/compact.png)](images/creator-review/compact.png) |

The primary row keeps GO LIVE, Record, Private break, Mute mics, Setup, Chat and Tools together. Less frequent commands move under Tools when their labels would wrap. Add and Edit sit directly above Sources. A narrow window shows one inspector at a time. There is still some scrolling inside individual inspectors.

| Private staging on a short screen | Advanced workspace with practice chat |
| --- | --- |
| [![Preview and Program with Take and Fade visible](images/creator-review/take.png)](images/creator-review/take.png) | [![Advanced workspace with a private support alert and an inset on Program](images/creator-review/advanced.png)](images/creator-review/advanced.png) |

## Which ideas held up

- **Separate layout choice from taking a scene live.** [StreamYard scenes](https://support.streamyard.com/hc/en-us/articles/35584990192404-How-to-use-Scenes) and its [layout controls](https://support.streamyard.com/hc/en-us/articles/13828085960724-Layouts-and-Custom-Layouts) show how to reuse a composition. [OBS Studio mode](https://obsproject.com/kb/obs-studio-overview) illustrates staging before a transition. Desktop Studio keeps Preview & Take independent of the workspace selector. A host can switch to Simple without unexpectedly cutting to the next scene.
- **Make the two-GPU path opt-in.** [OBS hardware encoding guidance](https://obsproject.com/kb/hardware-encoding) favors the main graphics adapter. This machine has a TITAN RTX, Radeon RX 9060 XT and Intel Graphics. Desktop Studio can try both hardware encoders at once, check decoded output and offer separate assignments. Two destinations share stream video. A local recording can also feed Replay. A three-second sample cannot predict performance for every game, resolution or driver.
- **Let a presenter bring the music down.** The [OBS compressor guide](https://obsproject.com/kb/compressor-filter) describes ducking with a sidechain. Here the audible voice mix controls attenuation after voice leveling. A private voice cannot push music down. Headphones, guest mix-minus and separate tracks retain their levels. Noise suppression remains a per-track choice.
- **Make clips and comments deliberate.** The [OBS replay workflow](https://obsproject.com/forum/resources/how-to-setup-instant-replay-in-obs-studio.613/) demonstrates saving recent output by hotkey. Desktop Studio saves an MKV without sending it back on air. A support alert opens a private review. Showing a comment takes a separate action. Operators who want an unmoderated feed can explicitly enable the Lite overlay.
- **Keep the controller optional.** [Elgato System Hotkey](https://help.elgato.com/hc/en-us/articles/360028234471-Elgato-Stream-Deck-System-Actions-Hotkey-Open-Website-Multimedia) can send key combinations. That covers saving a clip, previewing the next saved comment and showing or hiding a comment. A custom plugin for live key lights can wait for demand.

## Packaged workflows

The checks below used Windows portable builds with separate local profiles, generated video, generated audio and private practice comments. The operator checks used mouse and keyboard input. No public channel received a stream.

- A moving source appeared in the scene thumbnail. Dragging onto Preview made an inset while Program kept its original picture. Undo, Redo and Take produced the expected geometry.
- The operator enabled global shortcuts, switched to another foreground application, previewed a saved support message, showed and hid it and saved a 15-second clip. The resulting file decoded with motion and sound. No physical Stream Deck was used.
- Replay saved decodable clips before and during a Program recording, shared the active encoder and resumed independent buffering afterward. The recording also decoded. Changing recording state resets the history because the new encoder has its own timeline and keyframes.
- A quiet voice fixture exposed an early detector that sometimes left music at full level. Moving the detector after voice leveling produced roughly twice the original voice amplitude and one quarter of the music amplitude. Taking the presenter off Program restored the music and removed the presenter from Program. Separate tracks and settings after restart were checked.
- Two local RTMP servers received the same stream. Interrupting the secondary left the primary and recording running. Each feed could be stopped and restarted separately. Recordings from both receivers and the local recorder decoded with motion and audio.

### Checking actual frame timing

The corrected portable build saved a standalone replay clip, a replay clip during recording and a full local recording on each of the five encoder settings below. All 15 files decoded with the source tone and a maximum frame interval of 34 ms at 1280 × 720 and 30 fps.

| Setting | Encoder reported for the local file |
| --- | --- |
| NVENC | FFmpeg h264_nvenc |
| Quick Sync | FFmpeg h264_qsv |
| AMF | FFmpeg h264_amf |
| Auto | H264 Encoder MFT |
| Software | H264 Encoder MFT |

Successful decode alone missed a recording defect. Two Quick Sync recordings had a 900–966 ms startup gap. The replay using that recording had the same gap. The file writer's late request for another keyframe could restart an external encoder. The recorder now requests an opening keyframe once, before submitting frames. The largest interval was 34 ms at 30 fps in the corrected Program recording, the shared replay clip and a standalone clip. The packaged replay workflow now checks every decoded video timestamp and checks refusal to overwrite an existing clip.

In a concurrent dual RTMP run, Health showed one stream drop and no encode failures after the secondary reconnected. At that point the local recorder reported 21 dropped and four repeated frames. Its dropped counter includes incoming pictures replaced in the one-frame queue during initialization or slow encoding. All four direct receiver recordings and the local MKV had increasing timestamps with a maximum 34 ms interval. Steady timestamps can include repeated pictures.

An earlier RTMP-to-RTSP relay capture showed a backward timestamp near startup. A follow-up comparison used 21 pairs of direct RTMP and relayed RTSP readers on Quick Sync and 21 pairs on NVENC. None of those 84 captures logged the warning. This leaves the original failure intermittent. [MediaMTX timestamp handling](https://mediamtx.org/docs/references/configuration-file) and [FFmpeg RTP timestamp calculation](https://ffmpeg.org/doxygen/7.1/rtpdec_8c_source.html) illustrate why the two reader paths deserve separate checks. Use `STUDIO_PAIR_RELAY=1` with the dual RTMP workflow to exercise the relay. Direct RTMP remains the default. No timestamp warnings are suppressed.

### WHIP and the private RTSP receiver

The direct aiortc WHIP receiver got 660 H.264 pictures with increments of 3,000 ticks at 90 kHz and 2,216 audio frames with 10 ms intervals. The bitstream and independent local recording both decoded. A separate WHIP → MediaMTX 1.21.2 → RTSP → FFmpeg run captured 37 duplicate video timestamps. The local MKV from that same run had none.

Following [Game Capture's receiver workaround](encoding-defaults-validation-2026-10-14.md#mediamtx-to-ffmpeg-startup-verified-receiver-workaround), the private receiver can request the stream description and let the relay observe both tracks before starting the recorder. These measurements used the same 720p30 source with fresh local receiver instances. The initial picture time depends on the next keyframe.

| Receiver startup | Files with duplicate or backward timestamps | First picture in the file |
| --- | --- | --- |
| Cold | 4 of 4 | 974–1,195 ms |
| Primed for 500 ms | 0 of 6 | 291–419 ms |
| Primed for 700 ms | 0 of 8 | 117–243 ms |

The 700 ms group passed full audio and video decode with a maximum video interval of 34 ms. The extra wait happens **before capture**. A shorter leading audio segment in the saved file does not establish lower end-to-end latency. No timestamps were regenerated or filtered. These measurements apply only to the loopback setup.

The default `mixer-automation-e2e.py --mediamtx PATH` workflow still covers cold starts. Add `--warm-whip-relay` to use the 700 ms workaround on the private WHIP receiver. Both paths retain the FFmpeg log and reject non-monotonic timestamps. This option leaves the shipped publisher unchanged. Keep the cold-start incompatibility open.

## Two-hour run, December 14, 2026

The Windows portable build recorded a 1280 × 720, 30 fps show to MKV while sending the same 3,500 kbps H.264 stream to two separate loopback RTMP servers. NVENC handled the stream. Quick Sync handled the local recording and supplied replay video. Two Edge WebRTC guests sent moving synthetic cameras and separate tones. Practice chat supplied approved comments. This exercised the actual guest and publishing paths without sending a show to a public account.

| Observation | Result |
| --- | --- |
| Measured simultaneous output time | 7,204.47 seconds |
| Primary destination | 216,230 video packets and zero reconnects |
| Secondary destination | Four forced outages, four reconnects, live at shutdown |
| Full Program recording | 1,553,298,406 bytes and 216,241 decoded pictures |
| Replay | 12 saved clips and 10,489 decoded pictures, including a short first clip during warm-up |
| Frame timing across all 13 files | No decode errors or duplicate or backward timestamps. Largest video interval 34 ms. Largest audio interval 21.33 ms. |
| Guest motion | Both markers were detected in 36,040 of 36,041 samples at five samples per second. Longest observed interval between movements was 0.6 seconds. |
| Sound | The 440 Hz, 731 Hz and 1,180 Hz signals were present in all 3,604 complete two-second windows. |
| Receiver readback | Both servers supplied decodable video and sound at the start and near minute 110. |

Recording began before and ended after the timed live interval. Its video timestamp span was 7,208.0 seconds. The final audio sample ended about 161 ms after the last video timestamp. This measured timing and signal continuity. It did not measure human lip sync. At minute 110, the recorder had counted 50 incoming pictures dropped or replaced and 18 repeats. These counters include encoder startup. Guest frame counts grew more slowly in the last part of the run. The recording retained regular presentation timestamps throughout.

The full automation workflow with the 700 ms private receiver option also passed, including simultaneous WHIP and local recording, browser recovery, MCP, keyboard controls and restart. The unprimed WHIP relay check continued to fail and is reported separately above.

## Recording stops and short clips, December 14, 2026

The long recording above prompted a shorter check. Change scenes about 105 ms before pressing Stop, then inspect every decoded picture for the new scene. On the previous package Quick Sync lost the entire cut. NVENC and AMF saved one picture each. All three files decoded successfully, so a decoder exit code alone would have missed this.

The recorder now gives hardware encoders time to return delayed pictures and lets both recording queues finish writing. It only accepts timestamps through the last real submission. The encoder process can drain its output pipes during shutdown. Network destinations still stop independently.

Each row below covers Quick Sync, NVENC, AMF, Auto and Software on this PC. All 40 MKVs ended on the correct scene, contained the 731 Hz tone and decoded with increasing timestamps. The files matched the requested dimensions and frame rates.

| Canvas | Pictures of the last scene | Largest video interval | AMF Stop to idle |
| --- | --- | --- | --- |
| 1280 × 720 at 30 fps | 3 | 34 ms | 328 ms |
| 1920 × 1080 at 30 fps | 3–4 | 34 ms | 328 ms |
| 1920 × 1080 at 60 fps | 6–7 | 17 ms | 344 ms |
| 1280 × 720 at 60 fps | 6–7 | 17 ms | 344 ms |
| 1080 × 1920 at 30 fps | 2–4 | 34 ms | 188 ms |
| 720 × 1280 at 30 fps | 3 | 34 ms | 360 ms |
| 720 × 1280 at 60 fps | 6–7 | 17 ms | 328 ms |
| 1080 × 1920 at 60 fps | 7–8 | 17 ms | 359 ms |

At 720p30, the previous AMF Stop took 1,547 ms. These timings include polling the app for completion. The last audio sample in the three hardware recordings previously ended 102–123 ms after the timestamp of the last picture. With the fix that range was 14–33 ms at 720p30. This comparison uses the start of the last picture and includes AAC padding. It does not measure lip sync.

The recording clock and rehearsal use encoded video time, including the last picture's display interval. The clock matched the rounded video duration within 1 ms across all 40 files. Health and Last recording separate startup replacements from later drops. The [automation guide](mixer-automation.md) explains the new duration and frame counters.

Run [the late-cut workflow](../native-qt/e2e/mixer-record-stop-e2e.py) with a fresh report directory per run. Values `0` through `7` for `STUDIO_STOP_FORMAT` follow the table in order. Set `STUDIO_STOP_MODES` to the available modes on other machines, for example `qsv,software`.

```powershell
python native-qt/e2e/mixer-record-stop-e2e.py --package $package --report $report
```

### Recording under load

The [combined workflow](../native-qt/e2e/mixer-combined-recording-e2e.py) ran for 129.6 measured seconds with a private RTMP stream, Program, 16 source audio tracks and four separate source videos. All five recordings and both receiver captures decoded. The largest Program video interval was 34 ms. All 16 expected tones were present after the private break. During the break, all 21 recorded audio streams were silent. No worker restarted. Windows exposed no playback device, so the workflow verified two rejected monitoring requests. Headphone playback remains unverified.

Ending the Program writer unexpectedly left all four separate recordings running. In a separate abrupt-exit run, no file had playable video after 0.1 seconds. All five had video by the 0.7-second case. These observations are specific to this machine and run. A crash during startup can lose the opening.

With the Program writer suspended during Stop, ending Desktop Studio at both six and sixty seconds left five decodable MKVs each time. After relaunch, the one-minute files exported to five MP4s with 1,800 pictures each. The recovered Program retained its mix and four separate tracks with the expected tones.

### Receiver follow-up

With [MediaMTX 1.22.1](https://github.com/bluenviron/mediamtx/releases/tag/v1.22.1), 3 of 4 cold WHIP-to-RTSP captures had duplicate video timestamps. Enabling [absolute timestamps](https://mediamtx.org/docs/features/absolute-timestamps) on the private relay still produced duplicates in 4 of 4 cold captures. Priming the reader for 700 ms produced 8 clean captures across those two configurations. The cold-start issue remains open.

## Release boundaries

The local certificate signs a development build. Windows rejects its chain. The distribution check refused to package it with `-RequireTrustedSignature`. Use a trusted publisher identity before release and check the signed installer on a clean Windows machine. See [Microsoft signing options](https://learn.microsoft.com/en-ca/windows/apps/package-and-deploy/code-signing-options).

The [streamer roadmap](streamer-studio-plan.md) describes the remaining field work. Prioritize real hosts finishing a show, recovering from interruptions and opening usable files. The 80% audience target still needs user research.

## Reproduce the timing check

Run the [endurance workflow](../native-qt/e2e/mixer-live-endurance-e2e.py) with a fresh report directory. Once it has stopped both outputs and finalized the MKV, run the timeline tool with the same package and report. It uses the bundled FFmpeg to decode all Program audio and video and every saved replay. It counts repeated pictures separately from gaps in the presentation timestamps. Each MKV gets a local `.decode.json` report.

```powershell
python native-qt/e2e/mixer-verify-timeline.py --package $package --report $report
```

For a single recording, add `--file full.mkv` with its file name in the report. The tool identified the original 966 ms gap even though that file decoded without errors.
