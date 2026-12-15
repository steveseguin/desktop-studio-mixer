# Desktop Studio 0.10.0 for Windows

Run a show from a timed rundown, rehearse with the recording tracks you plan to use and manage two RTMP destinations independently. Studio can also stay in the tray while an MCP client operates it and checks the picture.

**Windows signing notice.** The app and installer are signed and timestamped with the same Social Stream Ninja certificate used for 0.9.4. Windows reported an untrusted certificate root on our release machine. You may see an unknown publisher or SmartScreen warning.

## Install or upgrade

Close Studio and run **desktop-studio-0.10.0-setup.exe** for an in-place upgrade. For a portable copy, extract **desktop-studio-0.10.0-windows-x64.zip** to a new folder and open **desktop-studio.exe**. Keep the other files alongside it. The shorter download names contain identical files. SHA256SUMS.txt lists the checksums.

## What to try

- **Run a rehearsal.** In Setup, compare encoder combinations, check preflight warnings and play back a short private recording. Include your separate camera and audio tracks to check the full setup before going live.
- **Bring guests on air.** Guests & slots shows the video resolution and frame rate Studio receives from each guest. Reconnect an interrupted guest and keep them backstage until you are ready.
- **Stay in control during a show.** Stage the next segment in Preview and Take when ready. A timer tracks overtime without switching scenes. If one RTMP destination fails, restart it while the other feed and local recording continue.
- **Feature chat.** Queue comments privately, check their appearance, then show or hide them on Program. Narrow windows make room for controls by folding Chat. Reopen it with the Chat button.
- **Protect recordings.** Studio estimates remaining disk time across the selected tracks and preserves the previous take if a new recording fails to start. Automatic monitor pacing reduces preview and thumbnail work under sustained load while keeping the Program frame rate setting.
- **Operate in the background.** Open File > Local AI / MCP. Inspect guests and output health, capture Studio screenshots, run a rehearsal or control recording while the app is minimized or in the tray.

See the [user guide](https://github.com/steveseguin/desktop-studio-mixer/blob/v0.10.0/docs/mixer-guide.md) and [MCP guide](https://github.com/steveseguin/desktop-studio-mixer/blob/v0.10.0/docs/mixer-automation.md).

## Windows release checks

We upgraded a 0.9.4 portrait show and verified its source identity, moving video, recording and preservation after uninstall. Packaged workflows also covered interrupted recording recovery, 1080p60 output, separate tracks, featured chat and background MCP control.

The two-hour private rehearsal used two simulated WebRTC guests, practice chat, two local RTMP receivers, NVIDIA NVENC streaming and Intel Quick Sync recording at 720p30. The secondary receiver recovered from four deliberate outages. The primary stayed connected and Studio never took focus. This run used local receivers and generated media. Internet delivery and different hardware can behave differently.

Studio reported one dropped stream frame, 11 recording frame repeats after startup and zero encoder failures. The full recording and 12 highlights decoded without errors. The largest video timestamp gap was 34 ms. The final Program video timestamp was about 18 ms before the audio ended.
