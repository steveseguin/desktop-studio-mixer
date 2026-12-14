# Desktop Studio Windows review, December 13, 2026

This review used a signed portable build, separate show files and private profiles on Windows 11. The machine had an NVIDIA TITAN RTX, Intel Graphics and an AMD Radeon RX 9060 XT. The [guide](mixer-guide.md#setup-and-rehearsal) covers the workflow. The [roadmap](streamer-studio-plan.md) tracks work that still needs real operators or external providers.

## From setup to a playable file

- Added Solo, Game, Interview and Vertical scenes. Swapped positions, used Undo and Redo, tried Spotlight, Grid and Solo, then reopened the saved show. Visually checked Setup at 150% display scaling. The workspace scrolls on small windows.
- Recorded a private ten-second rehearsal from a moving source and a 731 Hz tone. Watched the silent preview advance and exported MP4. The MKV and MP4 both decoded 304 frames over about 10.1 seconds, with a maximum frame interval of 34 ms. Each half-second audio window checked had signal. The recording summary counted 10 dropped inputs and zero repeats. That counter includes pending inputs superseded during startup. The file had no corresponding timestamp gap.
- Imported Combined and sparse session layouts, checked crop and geometry, reassigned slots, took Preview to Program and verified the recorded pixels and saved show. An invalid import left the show intact.
- The packaged automation run also exercised CLI and MCP commands, independent recording, RTMP, SRT, WHIP, browser recovery, keyboard selection, theme changes and Spanish menus.

## Guest and comment controls

A local guest invitation started backstage with Program audio disabled. Admission in Studio mode kept the picture off Program. Mute, audio permission and sending the guest backstage worked separately. This run did not involve a remote caller.

![Guests and slots with a guest backstage](studio-review-20261213/guests.png)

The practice workflow captured a moderator message and a tip through the Social Stream engine. It exercised text size, Mods, Thanks, Save and private preview cycling. Only the approved tip appeared in Program. Private break covered the card and Hide restored the original Program picture. The Lite workflow verified a transparent empty overlay and the appearance of one message. Moderation metadata, gifts and reconnect behavior still depend on the provider.

![Program after approving a practice tip](studio-review-20261213/tip.png)

## Encoder comparison

At 1280 × 720, 30 fps and 3 Mbps, the comparison recommended Intel Quick Sync. All five choices produced playable samples. Auto and software used H264 Encoder MFT. The three explicit GPU choices used FFmpeg. The NVIDIA selection fell back from Media Foundation to FFmpeg NVENC. The short comparison measures call time and playback consistency. A game or additional guests can change the ranking.

![Five encoder choices with their actual backends and playback results](studio-review-20261213/encoders.png)

The recording worker now retains the bounded opening queue while it starts. Previously it could discard the first keyframe, leaving 60 decoded frames from 90 submitted in the three-second sample. An initial keyframe request also preserves a prepared FFmpeg process that already guarantees a first live keyframe.

## Full-HD recordings

All 20 packaged runs at 1920 × 1080 produced a moving picture with distinct frames, increasing timestamps and the expected 731 Hz tone. Each run used a looping 60 fps source, 12 Mbps at 30 fps or 18 Mbps at 60 fps, and a short steady-state CPU sample. The maximum frame interval was 35 ms across the 30 fps runs and 19 ms across the 60 fps runs. No first-second interval exceeded 1.5 frame periods.

The table shows CPU time for the entire application process tree in equivalent busy cores. A value of 1.00 is one fully occupied logical processor. Each column names the compositor and target frame rate.

| Encoder selection | CPU 30 | GPU 30 | CPU 60 | GPU 60 |
| --- | ---: | ---: | ---: | ---: |
| Auto | 1.25 | 0.97 | 1.64 | 1.53 |
| NVENC | 0.96 | 0.86 | 1.20 | 1.04 |
| Quick Sync | 0.97 | 0.81 | 1.22 | 1.07 |
| AMF | 0.97 | 0.83 | 1.55 | 1.54 |
| Software | 1.11 | 1.04 | 1.49 | 1.39 |

NVENC and Quick Sync had the lowest CPU demand at 60 fps with GPU composition in this workload. Treat small differences as noise until repeated under game load. The measurements do not compare perceptual quality, power or total GPU utilization.

## Two publishers and an independent recording

Used two local MediaMTX servers, a moving pattern and a 731 Hz tone. In the NVENC run, enabled the second destination in Output settings. Disconnected and restarted the second server, stopped and restarted the first publisher and used the Studio dialog to stop the second. The remaining publisher stayed live. The independent recording continued until explicitly stopped. Four receiver files and the local MKV decoded with the expected tone. Receiver clips had moving pictures and increasing timestamps.

![Second destination stopped with the first still sending](studio-review-20261213/destinations.png)

In a Quick Sync run using the relay's RTSP readback, the secondary clip had repeated startup timestamps. The next run captured each published stream directly over RTMP. All four RTMP captures and the independent MKV decoded cleanly, including after server and publisher restarts. Simultaneous RTSP samples on that run also had increasing timestamps. The earlier relay timing fault remains intermittent and its cause is unresolved.

## Scope

The two publishers use a common format, bitrate and Program mix. Local loopback runs cannot qualify provider-specific RTMPS behavior, sustained uplink congestion or extended production sessions. The signing certificate chains to an untrusted root on this machine. The build is a local review package. No release was published.

The final archive uses the same signed executable as the full-HD runs. The Social Stream pack now includes the overlay gallery script declared by its manifest. ZIP integrity and executable identity were verified. The Windows x64 archive SHA-256 is `32c99d40b84c2afbd0b379b3fae14ec4af01f8af64843e87939e923b8e939528`.

## Reproduction

Use a fresh private report folder for each run. The scripts in `native-qt/e2e` accept `--package` and `--report`. Reports may include private show files and session URLs. Keep them outside the checkout.

| Script | Workflow |
| --- | --- |
| `mixer-setup-e2e.py` | Set `STUDIO_CHECK_ENCODERS=1` to include the comparison and apply the recommendation |
| `mixer-chat-operator-e2e.py` | Practice messages, real Program pixels and guest controls |
| `mixer-import-layouts-e2e.py` and `mixer-lite-overlay-e2e.py` | Layout and Lite regressions |
| `mixer-hardware-matrix-e2e.py` | Full-HD recordings and CPU measurements |
| `mixer-dual-rtmp-e2e.py` | Supply `--mediamtx` with the executable path. Set `STUDIO_PAIR_ENCODER` to choose an encoder, `STUDIO_PAIR_GUI=1` for desktop controls or `STUDIO_PAIR_RELAY=1` for RTSP readback |
| `mixer-automation-e2e.py` | Automation, local receivers, browser and accessibility workflows |
