# Desktop Studio Windows review, December 13, 2026

This review compares the previous portable build with a local Windows x64 review package. The [operator guide](mixer-guide.md#import-vdoninja-layouts) explains how to import a show and connect Lite. The [streamer roadmap](streamer-studio-plan.md) covers the visual review, product priorities and proposed usability study.

## What changed

- Imported scenes have layout diagrams and share numbered source assignments. Importing leaves Program alone. A numbered title can later become a camera, window, video, browser, image, color or Spout source using **Edit source**.
- Social Stream Lite opens in an operator window. Its scrolling overlay starts hidden, and you can stop the operator window separately. This uses the hosted Lite service. It requires a network connection and does not mirror the provider accounts or message history into the native Chat panel.
- A machine with no Windows playback devices now shows the missing output and disables Headphones. Connect an output and refresh to use it.
- Hardware H.264 preparation now uses the encoder handover path for low-latency FFmpeg encoders with no B-frames or custom options. It feeds eight marked preparation frames before live input, discards their packets and requires a keyframe at the live boundary. The input and timestamp queues keep their existing limits. A failed preparation retries with a fresh process. The tradeoff is extra work before the first live frame.
- The CPU conversion reads BGRA row pairs once for NV12 or planar I420. Native-size I420 also skips a full-frame copy. The approach follows Game Capture's packed pixel converter and retains Desktop Studio's SSE2 and scalar paths.

## Packaged application testing

| Workflow | Verified result |
| --- | --- |
| Export on the web and open on Windows | The VDO.Ninja Mixer export produced eight scenes using four shared slots. Live Studio exported a fixed duo template with two positions. Both files were opened through the Windows file picker. |
| Import and perform a scene change | Exercised invalid input, URL-encoded Combined boxes, repeated and sparse slots, crop, pixel coordinates, fit/fill, Base64 layout URL, duplicate assignments and skipped dynamic or empty scenes. Checked Undo, Redo and placeholder replacement. Preview and Program showed the correct stacking order after Take. The red inset over blue was present in the decoded MKV and after reopening the show. |
| Lite operator and overlay | A fresh hosted session produced a real overlay link. The setup page itself was rejected as input. The link survived saving, and the overlay began hidden. An empty visible overlay matched the underlying Program pixel for pixel. One synthetic message appeared once in the dock and changed the Program image. No social account was linked. |
| Headless controls and recovery | The packaged CLI, local API and MCP client exercised scene selection, independent recordings, portrait output, playback-device refresh, invalid device rejection, browser audio and transparency, worker recovery, language settings and keyboard navigation. An interrupted browser source has a gap while restarting. |
| Local receivers | Independent recordings and SRT and RTMP receiver files decoded with the expected 731 Hz tone. Additional 1080p30 SRT runs explicitly selected NVENC, Quick Sync and AMF. Each receiver file and its simultaneous local recording decoded cleanly, including the first 12 frames. |

## Encoder measurements

Windows reported an Intel Core Ultra 7 265K with Intel Graphics (32.0.101.9261), NVIDIA TITAN RTX (32.0.16.1047) and AMD Radeon RX 9060 XT (32.0.22042.14002). Explicit encoder choices reported FFmpeg h264_nvenc, h264_qsv and h264_amf. Auto reported a hardware H.264 Media Foundation transform without a vendor name. Forced software reported a software transform. GPU composition and video encoding are independent choices.

The packaged mixer played a 60 fps motion clip with a 731 Hz audio track. Each build produced 20 short 1080p H.264 file outputs with CPU and GPU composition, at 30 fps (12 Mbps) and 60 fps (18 Mbps). The table shows the **longest interval between decoded frames** in milliseconds across the two compositors. Normal intervals are about 33.3 or 16.7 ms.

| Encoder | 30 before | 30 review | 60 before | 60 review |
| --- | ---: | ---: | ---: | ---: |
| Auto | 37 | 34 | 18 | 20 |
| NVIDIA NVENC | 134 | 34 | 67 | 19 |
| Intel Quick Sync | 133 | 34 | 134 | 21 |
| AMD AMF | 133 | 34 | 67 | 19 |
| Software | 34 | 35 | 17 | 19 |

All 20 review files decoded with increasing timestamps, distinct motion and the expected tone. They averaged 29.99–30.00 or 59.95–60.01 fps per clip. None had a first-second gap over 1.5 frame periods or a blank frame in the first 12 decoded frames. End-of-run diagnostics reported **71 dropped frames across the previous 20 cases and zero across the review cases**. No hard encode failures were reported. Two to four no-output-yet polls were recorded for the explicit hardware paths. These short runs cannot establish long-session reliability.

The opening-frame check originally used whole-frame time units for raw video. Two files starting near a half-frame boundary triggered rounding warnings in that conversion. Frame timestamps in the files were increasing. The updated check uses the same microsecond time base as the full decode, retaining strict error and timestamp checks. All 20 original review files were decoded again using that check. A full repeat with 20 new recordings also passed with zero reported drops, zero hard encode failures and no opening-frame failures.

In an alternating local microbenchmark with the same input buffers, NV12 conversion took 0.424 → 0.369 ms at 720p and 0.979 → 0.830 ms at 1080p. A separate pixel gate checked NV12 and I420 against a scalar reference, including padding, odd dimensions, unaligned input and guard bytes. Whole-process CPU varied by encoder and compositor. The mean across these cases moved from 1.168 to 1.172 logical cores. There is no demonstrated overall CPU reduction. Auto and the compositor defaults are unchanged.

## Open limits

- The direct aiortc WHIP receiver delivered 365 video frames and 1,232 audio frames with increasing timestamps during a private 12-second run. The raw H.264 decoded cleanly. The MediaMTX 1.21.2 WHIP → RTSP → FFmpeg recording failed strict decode. Its first four distinct video frames shared the timestamp 1,021 ms. The simultaneous local file decoded cleanly. This remains an [open receiver-path issue](mixer-0.9.0-followup-validation.md#whip-receiver-limits-and-timestamp-attribution). The direct receiver result does not establish the cause.
- Windows exposed zero waveOut devices. The unavailable state was verified. Audible monitoring and physical reconnection still need a connected output. No real provider logins, public broadcasts, long soaks or game-load trials were part of this run.
- Layout import transfers geometry. Review crops and source assignments, especially for a changed aspect ratio. Session passwords, room connections, link targets, web effects and live audio settings stay out of the import.

## Reproduction and provenance

Use fresh report directories outside the repository. Lite reports and local browser profiles may contain private session links. Run the following from the repository root with the Windows QA dependencies installed and WebView2 available. The UI workflows need an unlocked desktop. Lite also uses Playwright and the hosted service.

```powershell
$package = "native-qt/dist/desktop-studio-streaming-review"
$reports = Join-Path $env:TEMP ([guid]::NewGuid().ToString())
python native-qt/e2e/mixer-import-layouts-e2e.py --package $package --report "$reports/layouts"
python native-qt/e2e/mixer-lite-overlay-e2e.py --package $package --report "$reports/lite"
python native-qt/e2e/mixer-hardware-matrix-e2e.py --package $package --report "$reports/matrix"
python native-qt/e2e/mixer-automation-e2e.py --package $package --report "$reports/automation"
```

For the relay workflow, run the last command again with a new report directory and `--mediamtx` pointing at the local MediaMTX executable. The independent WHIP receiver is in `native-qt/e2e/whip-reference-receiver.py`.

The base checkout was `d859613`. Desktop Studio, Game Capture and SSN App were pulled on main. The Social Stream checkout was on beta with unpublished work, and VDO.Ninja had no remote main branch. The review used fetched snapshots of Social Stream main and VDO.Ninja's default branch without switching either checkout. The local package used the Social Stream main snapshot.

The review ZIP is a named build separate from the released 0.9.4 download. Windows reported an untrusted root for the local signing certificate. The review ZIP and the packaged executable have these SHA-256 values.

| File | SHA-256 |
| --- | --- |
| `desktop-studio-streaming-review-windows-x64.zip` | `e0bb11cc411dd27e027b0a43a9a28114efd1008e420f527f2a7b6c682ecfc766` |
| `desktop-studio.exe` | `5004ba2ff0b028fff5f48d203c8a7b8b7dff5405f39ada457615612f6fc425dc` |
