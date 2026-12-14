# Desktop Studio roadmap for everyday streaming

## Product goal

A solo operator can set up, rehearse, go live, record, handle an interruption and leave with usable files in one Windows application. Start with four shows that exercise the common needs. Treat 80% coverage as a goal to measure with streamers. No audience share has been established.

| Show | First successful session | What to validate |
| --- | --- | --- |
| Solo stream or tutorial | Camera, microphone and a shared window, with a title and chat | Clear speech, no doubled desktop sound, readable screen and no private setup on air |
| Gaming | Game audio, microphone, camera inset, chat and local recording | Stable motion under GPU load, quick mute and a usable recording after a disconnect |
| Interview or podcast | Two to four people, backstage check, guest return and a private conversation | Every person hears the others, off-air controls work and separate tracks import into an editor |
| Vertical live show | Portrait scene, phone camera and captions or comments | Faces and text clear of platform controls, correct aspect and easy switching |

## Visual review and decisions

The December 13 review used the packaged Windows app and fresh profiles. The reference pages ran from remote snapshots with local example rooms. The SSN desktop review used Electron with a separate profile. Game Capture was reviewed through its checked-in Windows screenshots and source.

| Reference | What worked visually | Decision for Desktop Studio |
| --- | --- | --- |
| Desktop Studio, base `d859613` | The canvas stays prominent, but the lower Sources controls scroll out of view. Identical scene icons made eight imported scenes hard to distinguish. | Added small layout diagrams, a visible Import layouts button and a first-run Lite entry. Next, keep common layout presets directly beneath the canvas. |
| VDO.Ninja Mixer, `33c7a5b0` | The colored rectangles make guest positions readable without live thumbnails. | Import the real session and layout formats. Preview numbered boxes and share source assignments across scenes. Keep room credentials and external media out of the import. |
| VDO.Ninja Live Studio, same snapshot | The scene rail, preset strip and separate Guests, Chat, Design and Output panels keep the center clear. | Support fixed template scenes now. Next, offer a compact side panel and one-click Solo, Duo, Screen, Picture, Grid and Vertical presets. Preserve keyboard access. |
| VDO.Ninja Podcast, same snapshot | A short setup screen separates microphone, optional camera and disk checks. | Put a skippable rehearsal before the first broadcast. Show input levels and an actual ten-second recording with playback. |
| Social Stream Lite, `ea054b1aa` | Source status, a single overlay link and a test message close the setup loop. | Open the hosted operator window privately. Add its overlay unchecked. Keep native comments for selecting one message. Show disconnected sessions and prevent accidental double capture next. |
| SSN App, `93f79e8` | The source rail and Multistream page separate incoming media from destination status. Music and automation are separate tools. | Keep advanced tools optional. Reuse the destination model and share an encode across compatible destinations. Avoid loading a second chat system on every startup. |
| Game Capture, `e454ee0` | Basic setup is short. Advanced settings and stream health are distinct. | Keep protocol details behind Output settings. Reuse the single-pass conversion approach, then add in-app encoder measurements and visible fallback reasons. |

## Implementation status, December 2026

The Windows build covers first setup, running a show alone, encoding and dual publication. The [workspace review](creator-workspace-review.md) includes the before and after views, design references and packaged workflow results.

| Area | Available in Desktop Studio | Next evidence to collect |
| --- | --- | --- |
| Getting started | Four starter scenes, Program checks, a private ten-second rehearsal, recording review and MP4 export | First-time completion on a laptop, recovery after interruption, keyboard-only use and editor import |
| Solo operation | Responsive workspaces, live thumbnails, source placement, slot swaps, global hotkeys and individual guest controls | Physical Stream Deck, guest return audio and four simultaneous callers on a laptop |
| Comments | Private Lite operator and optional scrolling overlay, native filters, private support alerts and a saved-comment preview queue | Live provider coverage, long scrollback and reconnect handling for each service |
| Audio and highlights | Voice leveling, automatic ducking and 15/30/60-second keyframe-aligned replay clips | Human speech, room noise and editor import of longer shows |
| Encoding | Comparison of Auto, NVENC, Quick Sync, AMF and software with decoded samples plus a simultaneous hardware pair check | Sustained game load, additional drivers and the total cost of moving frames between adapters |
| Publishing | Two matching RTMP or RTMPS outputs share H.264 with separate queues, reconnect and stop controls. Program recording has its own encoder. | Long RTMPS runs against providers, upload saturation and service-specific ingest behavior |

Keep automatic replies, spoken comments and unattended posting out of the default workflow. The operator explicitly approves featured comments. Use the separately enabled Lite overlay for an uncurated feed. Keep different aspect ratios, bitrates or per-platform graphics for a future multi-encode workflow. Sharing a single video stream keeps the common two-service case simple.

## Original priorities and acceptance criteria

### 1. Make the first successful recording easy

- Offer Solo, Game, Interview and Vertical templates alongside **Open show** and **Import layouts**. Let people rehearse with labeled placeholders before granting device access.
- Add one setup checklist for live picture, input meter, headphone routing, duplicate audio, destination, disk space and a local recording. A check should name the failing source and offer a direct fix. Allow skip for optional sources.
- Show destination, elapsed live and recording time, last output error and free recording time without opening settings. Let the operator hide advanced controls without losing the canvas or mute button.
- Verify at 1366×768, 150% scaling, keyboard only and an enlarged font. Track time to first playable recording, time to first successful stream, and where people abandon setup.

### 2. Make a show easy to operate alone

- Add per-scene guest slots that can be reassigned without editing a shared source. Show backstage, audible, visible and monitoring states separately. Rehearse guest admission with microphones muted, then verify the recorded return audio.
- Add the most requested Lite features to the native dock in order of observed use. Start with visible reconnect status, readable text sizes, a scrolling feed, saved comments, alerts and moderator filtering. Keep account setup separate from Program. Require a deliberate action for replies, text-to-speech and automation.
- Keep one source of truth for each connected chat. Use a controlled message ledger to check missing, duplicate and deleted comments through reconnect, scrollback and busy chat. Verify a private practice message reaches the final picture.
- Add a recording summary with file locations, isolated track names, recovery status and one-click MP4 export. Verify the result in an editor after both a clean stop and an interrupted session.

### 3. Make performance predictable across GPUs

- Measure the complete pipeline with motion and audio. Start with 720p30, 1080p30 and 1080p60, plus portrait. Exercise CPU and GPU composition independently from NVIDIA NVENC, Intel Quick Sync, AMD AMF and software encoding. Record the **actual** adapter and encoder, encode delay, dropped and repeated frames, audio gaps, memory and receiver playback.
- Show a short, optional recommendation based on a private recording on this PC. Retain explicit encoder choices. When Auto falls back, identify the failing stage and the encoder now in use. Invalidate measurements after driver, device or format changes.
- Compare streaming alone with concurrent Program recording, separate sources and guest returns. Try moving recording to a second adapter only when the measured gain exceeds transfer and synchronization costs. Repeat under game load before changing defaults.
- Profile CPU readback, the Program frame copy and encoder worker transfer before redesigning surfaces. Preserve worker isolation and bounded queues. Treat per-stage speedups separately from end-to-end CPU and frame delivery.

### 4. Add multiple destinations without multiplying the work

- Begin with two private RTMP destinations and an independent recording. Copy compatible encoded packets to separate bounded queues. Give each destination its own status, retry, stop and keyframe recovery. One slow destination must not stall the other or recording.
- Add a separate encode only for incompatible bitrate, orientation, codec or overlay requirements. Show estimated upload and encoder use before starting. Keep advanced routing and provider-specific automation out of the initial setup.
- Verify late join, reconnect, loss and a destination going offline. Check actual remote picture, audio, timestamps and independent recording. Track the WHIP-to-RTSP startup timestamp issue as a separate receiver compatibility case.

## Measuring the 80% goal

Recruit a mix of operators from the four workflows, including first-time streamers and laptop users. Ask each to create their own show, rehearse, stream to a private receiver, handle one interruption and locate a playable recording. Count unassisted completion, including setup failures, and separately count how many required another production tool. Review failures by workflow and hardware. Prioritize changes that remove the most repeated obstacles. A small lab sample or a codec matrix cannot establish population coverage.

See the [implementation guide](mixer-guide.md#import-vdoninja-layouts) and [Windows review results](studio-layout-review.md).
