# Desktop Studio

A Windows studio for live streams, podcasts, interviews and recordings. Mix cameras, games, guests and browser overlays in one workspace, powered by VDO.Ninja.

**[Download for Windows](https://github.com/steveseguin/desktop-studio-mixer/releases/latest)** · [Website](https://steveseguin.github.io/desktop-studio-mixer/) · [User guide](docs/mixer-guide.md)

[![Desktop Studio with a welcome scene in Preview, a game and overlay in Program, scene controls and the audio mixer.](media-assets/screenshots/02-preview-and-program.png)](media-assets/screenshots/02-preview-and-program.png)

*Actual app screenshot. [More screenshots and a short walkthrough](media-assets/README.md).*

## Make your show

- **Scenes and sources:** windows/games, webcams, video, images, titles and transparent browser overlays with audio.
- **Your workspace:** edit directly on one canvas, or stage scenes in Preview before taking them live. Landscape and portrait formats.
- **Audio and guests:** track meters, mute/gain, headphone monitoring, VDO.Ninja guest invitations with mix-minus, wireless cameras and social chat overlays.
- **Stream and record:** independent local recording alongside VDO.Ninja, RTMP/RTMPS, SRT or WHIP output. Advanced destinations include RTSP, UDP and RIST.
- **Local control** includes CLI, HTTP, headless operation and screenshots. Open **File > Local AI / MCP** to [connect an assistant](docs/mixer-automation.md#mcp) directly to Studio. No Node.js install is needed for MCP.

**[0.10.1 for Windows](docs/mixer-0.10.1-release.md)** adds verified publisher signatures to the application and installer.

### New in [0.10.0](docs/mixer-0.10.0-release.md)

- **[Show rundown](docs/mixer-guide.md#run-a-show-from-a-rundown)** lets you stage the next segment, check Preview and Take when ready. The clock tracks overtime without switching scenes.
- **[Background control](docs/mixer-automation.md#keeping-studio-in-the-background)** keeps MCP and app screenshots available in the tray. Read a single resource to follow live output or recording progress in a large show.

- **[Workspaces and replay](docs/mixer-guide.md#workspaces-and-replay)** give you compact controls, moving scene thumbnails, drag-and-drop placement, saved highlights and stream health.
- **Voice and music** can level presenters and automatically lower background sound during speech. **Compare encoders** can verify a second GPU for recording while you stream.
- **[Setup and rehearsal](docs/mixer-guide.md#setup-and-rehearsal)** offers four starter scenes, audio and video checks, an encoder comparison and a private ten-second recording with playback and MP4 export.
- **Guests and slots** assigns or swaps pictures within one scene. The layout buttons below the canvas arrange presenters with a click.
- **Chat** adds moderator filtering, operator text sizes and a private preview queue for saved comments.
- **[Two RTMP destinations](docs/mixer-streaming.md#two-rtmp-destinations)** share a video encoder. Stop or restart either feed while the other and your independent recording keep running.
- **[Import layouts](docs/mixer-guide.md#import-vdoninja-layouts)** from VDO.Ninja Mixer or Live Studio. Preview the scenes, assign cameras or guests and fill empty slots later.
- **[Social Stream Lite](docs/mixer-guide.md#social-stream-lite)** opens in a private window and can feed a scrolling, transparent chat overlay.

## Get started

1. Install the Windows x64 build, or extract the portable ZIP and open `desktop-studio.exe`.
2. Choose **Add source**, arrange your scene, and check the audio meters.
3. Use **Record...** for a local recording, or choose **Output settings** and **GO LIVE**.

Browser sources require [Microsoft WebView2 Evergreen](https://developer.microsoft.com/microsoft-edge/webview2/). Its browser engine updates separately. Start at 720p30 / 3 Mbps and leave upload headroom for audio, guest returns and recovery traffic. See the [illustrated encoder guide](https://steveseguin.github.io/desktop-studio-mixer/docs/encoder-guide/) for other formats.

## Guides

| Need | Read |
| --- | --- |
| Recommended resolution, bitrate, encoder settings and CPU/GPU cost | [Illustrated encoder guide](https://steveseguin.github.io/desktop-studio-mixer/docs/encoder-guide/) |
| Scenes, camera controls, guests, audio and recording recovery | [User guide](docs/mixer-guide.md) |
| Windows workflows, GPU measurements and remaining limits | [Packaged app review](docs/studio-all-in-one-review.md) |
| Destinations, codecs, bitrate and loss recovery | [Streaming guide](docs/mixer-streaming.md) |
| AI assistants, CLI, API and headless control | [Automation](docs/mixer-automation.md) |
| Browser isolation, requirements, building and test results | [Technical details](docs/mixer-technical.md) |
| Screenshots, video and machine-readable asset descriptions | [Media library](media-assets/README.md) |

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Contributions require the signed
[Contributor License Agreement](CLA.md), which gives
Steve Seguin rights to relicense contributions, including under MIT or
proprietary terms.

Based on [Game Capture](https://github.com/steveseguin/game-capture). [AGPL license and attribution](LICENSE).

Encoding: [streaming defaults and advanced policy](docs/streaming-defaults.md).
