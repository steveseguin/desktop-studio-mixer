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

Successful decode alone missed a recording defect. Two Quick Sync recordings had a 900–966 ms startup gap. The replay using that recording had the same gap. The file writer's late request for another keyframe could restart an external encoder. The recorder now requests an opening keyframe once, before submitting frames. The largest interval was 34 ms at 30 fps in the corrected Program recording, the shared replay clip and a standalone clip. The packaged replay workflow now checks every decoded video timestamp and checks refusal to overwrite an existing clip.

In a concurrent dual RTMP run, Health showed one stream drop and no encode failures after the secondary reconnected. At that point the local recorder reported 21 dropped and four repeated frames. Its dropped counter includes incoming pictures replaced in the one-frame queue during initialization or slow encoding. All four direct receiver recordings and the local MKV had increasing timestamps with a maximum 34 ms interval. Steady timestamps can include repeated pictures.

An earlier RTMP-to-RTSP relay capture showed a backward timestamp near startup. A follow-up comparison used 21 pairs of direct RTMP and relayed RTSP readers on Quick Sync and 21 pairs on NVENC. None of those 84 captures logged the warning. This leaves the original failure intermittent. [MediaMTX timestamp handling](https://mediamtx.org/docs/references/configuration-file) and [FFmpeg RTP timestamp calculation](https://ffmpeg.org/doxygen/7.1/rtpdec_8c_source.html) illustrate why the two reader paths deserve separate checks. Use `STUDIO_PAIR_RELAY=1` with the dual RTMP workflow to exercise the relay. Direct RTMP remains the default. No timestamp warnings are suppressed.

## Release boundaries

The local certificate signs a development build. Windows rejects its chain. The distribution check refused to package it with `-RequireTrustedSignature`. Use a trusted publisher identity before release and check the signed installer on a clean Windows machine. See [Microsoft signing options](https://learn.microsoft.com/en-ca/windows/apps/package-and-deploy/code-signing-options).

The [streamer roadmap](streamer-studio-plan.md) describes the remaining field work. Prioritize real hosts finishing a show, recovering from interruptions and opening usable files. The 80% audience target still needs user research.
