# Architecture

LiteClip is one 64-bit process, written in C++20 against Win32, Direct3D 11, Windows Graphics Capture (WGC), Media Foundation and WASAPI. It uses no third-party libraries. The source has two parts:

- **The engine** (`liteclip_engine` static library: `src/core`, `buffer`, `media`, `capture`, `encode`, `audio`, `session`, `export`, `detect`, `resource`, `edit`). It has no UI and is used by the app and by the tests.
- **The app** (`src/app`, `src/ui`): the window, tray, hotkey, game monitor, controller, and the Clips window (gallery and editor).

```
                        ┌──────────── UI thread (STA) ─────────────┐
 WinEvent hooks ──────► │ GameMonitor ─ classify foreground window │
 RegisterHotKey ──────► │ HotkeyManager          MainWindow / Tray │◄── WM_APP_STATUS / NOTICE
 WTS / power / display ►│                                          │
                        └───────────────┬──────────────────────────┘
                                        │ commands (posted, never blocking)
                        ┌───────────────▼──────────────────────────┐
                        │ Controller worker thread (MTA)           │
                        │ state machine, retries, budget checks,   │
                        │ owns the CaptureSession and ClipExporter │
                        └───────┬──────────────────────────┬───────┘
                                │                          │ snapshot (index copy)
   ┌────────────────────────────▼─────────────┐   ┌────────▼──────────────────┐
   │ CaptureSession                           │   │ ClipExporter thread       │
   │  WGC frame pool (free-threaded)          │   │  (background priority)    │
   │   └► VideoScaler: BGRA→NV12, letterbox   │   │  reads packets from ring, │
   │       └► VideoEncoder (async MFT, GPU)   │   │  Mp4Muxer → .partial →    │
   │            └► H.264 Annex B → AVCC ──┐   │   │  verify → atomic rename   │
   │  WASAPI loopback / process loopback  │   │   └───────────────────────────┘
   │   + microphone → AudioMixer (QPC     │   │
   │     timeline) → AudioEncoder (AAC) ──┤   │
   │                                      ▼   │
   │                ReplayBuffer (ring of compressed packets + keyframe index)
   └──────────────────────────────────────────┘
```

## Threads

| Thread | Work |
|---|---|
| UI (STA) | Window messages, tray, the hotkey (WM_HOTKEY), WinEvent callbacks (out-of-context, delivered to this thread), dialogs. It never waits on capture work. |
| Controller worker (MTA) | Every state change goes through this one serial queue: start or stop sessions, pause or resume, timed retries, a 1 s status heartbeat, and a statistics log line every 60 s. |
| WGC frame pool | A free-threaded `Direct3D11CaptureFramePool` delivers frames on a system thread. The session copies the newest frame into its own texture and signals the encode thread. |
| Video encode | Paces output at the configured frame rate from the QPC session clock. It repeats the last frame when the source is idle, so the buffer timeline has no gaps. It scales and converts on the GPU, then submits to the async MFT. |
| Audio capture and encode | Event-driven WASAPI capture (process loopback, endpoint loopback, microphone). The mixer places samples on the session timeline by QPC position and fills gaps with silence. The AAC MFT encodes 1024-frame packets. |
| Exporter | One worker at `THREAD_MODE_BACKGROUND_BEGIN` (low CPU and I/O priority). At most two exports are queued. |
| Thread pool | `RegisterWaitForSingleObject` on the game's process handle (game exit detection). |

## Capture state machine

`src/core/CaptureState.*` defines the states and the allowed transitions. The controller logs every transition as `STATE <NAME>`, and the end-to-end tests check those lines.

```
DISABLED ──enable──► WAITING_FOR_GAME ──game in front──► INITIALIZING ──first packets──► BUFFERING
    ▲   (desktop: ─────────────────────────────────────► INITIALIZING)                     │  ▲
    │                                                         minimized (or unfocused*)  ▼  │ visible again
    │                                                                                  PAUSED
    │                                          game exits / target changes / disable      │
    └──────────────── STOPPING ◄──────────────────────────────────────────────────────────┘
 * only with "Pause when the game is in the background"; by default an unfocused game keeps buffering
 IDLE: armed but suspended (locked, sleeping, secure desktop) — buffer cleared
 ERROR: capture failed (retried after 2 s, 5 s and 10 s, then it gives up), the configuration cannot run,
        or there is too little free memory or disk space (checked again every 15 s)
```

**Privacy rules in the state machine**
- Leaving a session state for DISABLED, IDLE or WAITING_FOR_GAME always goes through STOPPING, which destroys the session and its buffer.
- Pausing keeps the buffer but stops reading frames and audio at once: the WGC frames are dropped and the audio clients are stopped.

## Game detection (`src/detect`, `src/app/GameMonitor.*`)

1. Four WinEvent hooks wake the monitor:
   - `EVENT_SYSTEM_FOREGROUND`
   - `MINIMIZESTART` / `MINIMIZEEND`
   - `MOVESIZEEND`
   - `DESKTOPSWITCH`

   Wake-ups are combined into one rescan after 120 ms. LiteClip does not poll, except for a 1 s check while a game is in front but its window is not capturable yet (for example, still loading at 0×0).
2. The monitor takes the root of the foreground window and opens its process with `PROCESS_QUERY_LIMITED_INFORMATION` to read the image path.
3. `ClassifyProcess` decides in this order:
   1. The user's ignore list.
   2. The user's game list.
   3. The built-in deny list (launchers, browsers, chat, IDEs, Roblox Studio, shells, utilities).
   4. Known executables.
   5. Minecraft Java (`javaw.exe` with a GLFW window titled "Minecraft…").
   6. Store install layouts:
      - `steamapps\common\<Game>`
      - Epic `.egstore`
      - Battle.net `.build.info`
      - `XboxGames\…\Content`
4. Window rules: the window must be visible, top-level, not minimized, not cloaked, not a tool window, and at least 320×240.
5. `GetWindowDisplayAffinity` is checked. A window that excludes itself from capture is reported as protected and is never captured.

Detection only reads the window and the image path. It never injects code, reads process memory or needs elevation.

## Video path

- `WgcCapture` uses `CreateForWindow` (game mode) or `CreateForMonitor` (desktop mode). It sets `IsBorderRequired(false)` where available and keeps the cursor visible.
- Window capture is cropped to the client area: the DWM extended frame bounds are mapped to the client rectangle on every frame, so the title bar and borders never appear.
- `VideoScaler` uses `ID3D11VideoProcessor` to scale and convert BGRA to NV12 (BT.709, limited range) in one GPU pass.
  - It letterboxes or pillarboxes to keep the aspect ratio (`FitRect`).
  - A source smaller than the output is upscaled with a one-time notice, never silently.
- `VideoEncoder` enumerates H.264 MFTs for the capture adapter's LUID (`MFTEnum2`), preferring hardware.
  - Settings: CBR, GOP = 1 s, no B-frames, low-latency mode.
  - Input textures come from a fixed pool that is recycled through tracked samples. When every slot is busy, a frame is counted as dropped rather than queued without limit.
  - The software Microsoft H.264 MFT is used only when the user allows it, and is otherwise refused.
- `H264Nal` converts the encoder's Annex B output to AVCC (length-prefixed). It extracts the SPS and PPS, and detects keyframes from the NAL unit types.

## Audio path

Each enabled source is captured by its own WASAPI client and becomes its own track:

| Source | Mode | How |
|---|---|---|
| Game | game | process loopback (`ActivateAudioInterfaceAsync`, `AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK`, `PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE` on the game's process id); needs build 20348 or later |
| Each app (Spotify, Discord, ...) | both | the same activation on the app's process tree, one client per app, found while recording (below). Track named after the app |
| All audio | both | without process loopback (before build 20348): loopback of the default render device, one track for everything that plays, and no Game track |
| Microphone | both | the default capture device, opened with `AUTOCONVERTPCM` to 48 kHz float stereo; on by default |

Finding apps (`src/audio/AudioApps`):
- `FindAudioApps` lists the audio sessions (`IAudioSessionManager2`) on every active playback device and skips system sounds, LiteClip itself, the game's process tree and audio routers (Voicemeeter, Audio Repeater, Audio Router), which play other apps' sound again.
- A session's process is grouped into its app: it climbs to the outermost parent with the same executable (Discord's and browsers' helper processes), and from a WebView2 host process to the app that embeds it, never to a process whose tree contains the game. The app is keyed by its lower-case executable name; its name is the executable's `FileDescription`.
- The audio thread scans at start, at once when any app opens a session (`IAudioSessionNotification`), on playback-device changes, and every 5 s as a fallback. A repeat scan skips session owners it has seen (about 4 ms; a full scan with a process snapshot is about 20 ms).
- Each app gets a process-loopback client and a mixer input. Its clip track is created on its first sound above about -80 dBFS, so silent apps add no track. Processes of one app share a track, and an app that closes and comes back keeps its track. After 8 app tracks, further apps share one "Other apps" track. An app whose process exits is released after its last audio is mixed.
- New tracks reach the replay buffer through `onTrackAdded` → `ReplayBuffer::SetAudioSourceTrack` before their first packet. The exporter already handles tracks that start after the clip's start, with a leading empty edit.

- `AudioMixer` keeps one timeline per input (inputs can be added and reused while recording) and, on each pull, returns each input's own samples.
- `AudioCapture` builds the mix from them: the game and microphone at 100%, each app at its saved volume (`Config::appVolumes`, 0 to 200% or muted; changed live with `CaptureSession::SetAppVolumes`), clamped. Each track gets the unscaled audio of its inputs, so the editor can still change any app.
- The mix is encoded at 192 kbps as track 1, the game and microphone at 128 kbps, and each app at 96 kbps, all on the same frame counter, so every track has identical timestamps. The buffer budget reserves room for 9 app tracks.
- The muxer names every track (`hdlr` name: "Mix", "Game", "Microphone", "Spotify", ...) and marks the source tracks disabled (`tkhd` flags), so players play only the mix. One mixed track is what the spec's "one audio track" requirement protects (every player and upload site plays it); the source tracks are extra data for the editor.
- Device changes and invalidation are handled by reopening the stream, and the mixer fills the gap with silence.
- `AudioMixer` places each packet at `QPC position − session start − paused time`, so audio and video share one clock.
- `AudioEncoder` (AAC-LC MFT) stamps output packets from a frame counter, which avoids drift. Measured A/V offset after decoding: 6 ms (see BENCHMARKS.md).

## Replay buffer (`src/buffer`)

- `ByteStore` is one contiguous ring:
  - Memory mode: `VirtualAlloc`, committed once at the planned size.
  - Disk mode (opt-in): a hidden temporary file opened with `FILE_FLAG_DELETE_ON_CLOSE`, so the OS deletes it even if LiteClip is killed.
- `ReplayBuffer` appends packets at monotonic byte offsets and keeps a fixed-capacity index of packet metadata plus a keyframe list.
  - Eviction is by time (retention = duration + one GOP).
  - When the byte ring or the index would overflow, the oldest packets are evicted early and counted as forced evictions. Planned sizes keep this at zero (verified by the 8-hour simulation).
- `Snapshot(duration)` copies only the index for the newest keyframe-aligned window.
  - It starts on the keyframe at or before the requested start.
  - It ends where both tracks have data (audio runs about 100 ms behind live).

  The exporter reads payloads afterwards. A writer that overwrites a payload the exporter is still reading is detected by offset checks, and the export fails with a clear message instead of writing corrupt data.
- `PlanBuffer` (`src/core/Budget.*`) sizes the ring from bitrate × (duration + GOP + 1 s) × 1.25 headroom. It adds an overhead estimate per resolution and validates the total against the 1536 MB budget and against available physical memory.

## Export (`src/export`, `src/media/Mp4Muxer.*`)

1. `Mp4Muxer` writes ISO BMFF with the `moov` box before `mdat` (fast start), from the snapshot's metadata:
   - `avc1`/`avcC` and `mp4a`/`esds` (AudioSpecificConfig 0x1190 for 48 kHz stereo).
   - `stts`, `stss`, `stsc`, `stsz` and `stco` tables (`co64` when offsets pass 4 GB).
   - Edit lists only where needed (an empty edit when audio starts after video).
2. The file is written to `<name>.mp4.liteclip-partial` (hidden, `CREATE_NEW`), flushed, and verified by re-parsing its boxes and sizes (`Mp4Inspect`).
3. It is renamed to its final unique name with `MoveFileEx(MOVEFILE_WRITE_THROUGH)` without replace. If the name was taken in the meantime, it retries with a new unique name.
4. Leftover partial files from a crash are removed at the next start. Finished clips are never touched.
5. Free space is checked before writing. Disk-full, access-denied and overwritten-payload failures each produce a specific message.

## Clips window (`src/ui/ClipsWindow.*`, `ClipGrid.*`, `Timeline.*`; engine part in `src/edit`)

One top-level window with two views, created on first use (it costs nothing until it is opened).

**Gallery.** `ScanClips` lists `*.mp4` in the clips folder (not recursive, skipping partial and hidden files); `GameFromFileName` takes the game from the `Name_YYYY-MM-DD_HH-MM-SS` pattern. A background thread (`THREAD_MODE_BACKGROUND_BEGIN`) reads each clip's duration from its `moov` box and decodes one frame as a thumbnail (`MakeClipThumbnail`: Source Reader with video processing to RGB32, aperture-cropped, HALFTONE-scaled), visible cards first. A `FindFirstChangeNotification` thread refreshes the list when files change. Favorites are a JSON list of file names in `%LOCALAPPDATA%\LiteClip\favorites.json`. Delete uses `IFileOperation` with `FOFX_RECYCLEONDELETE`; rename never overwrites.

**Editor.**
- `ClipInfo` reads the video stream (Media Foundation) and the audio source tracks by MP4 track id (`Mp4Inspect`), because Media Foundation's MP4 source numbers audio streams in its own order and exposes no track names (see DECISIONS.md, D23). A clip without source tracks (older clips, other apps' files) is edited as one "Audio" track. App tracks start at the saved volume for that app (matched by track name).
- `EditModel` holds the kept parts as a sorted list of source-time ranges, plus a volume and mute per track, with a 200-step undo history. Gestures (dragging an edge or a slider) are one undo step. Mapping functions convert between source time and edited (output) time.
- `ClipPlayer` runs on its own thread: a `VideoDecoder` (Source Reader with the D3D11 device manager, NV12) feeds `FrameBlitter` (D3D11 video processor, aspect-fit into a flip-model swap chain on the preview window). One `AudioDecoder` per track (our own demuxer reading the track's samples, decoded by the system AAC decoder MFT) is mixed with the current gains into a shared-mode WASAPI stream, whose clock drives the video. Removed parts are skipped during playback.
- `ComputePeaks` builds the waveform (100 peaks per second) for each track on a background thread.
- `RenderClip` exports on a below-normal-priority thread: it decodes the kept video parts, scales them with the video processor into encoder textures, encodes with the same `VideoEncoder` (hardware MFT) as capture, and mixes the kept audio (with the chosen volumes) into a new Mix track. Unmuted sources are written again as separate tracks; muted ones are left out of the file. The result is written as `<name>.liteclip-partial`, verified with `Mp4Inspect` and renamed, like a capture export. The source file is only read.

## Resource and privacy safeguards

- Memory and CPU are sampled every 60 s (`ResourceMonitor`). A low-memory notification from the system raises a warning notice.
- Locking the workstation (`WTS_SESSION_LOCK`), suspend (`PBT_APMSUSPEND`), the display turning off (`GUID_SESSION_DISPLAY_STATUS`) and a non-default input desktop (UAC or secure attention) all move the controller to IDLE and destroy the buffer.
- Logs are local (`%LOCALAPPDATA%\LiteClip\logs`) and rotate at 1 MB with one backup. They record executable names and states, never window titles or clip contents.
- The executable is linked with ASLR, NX, high-entropy VA and Control Flow Guard. It restricts DLL search to System32, enables heap-corruption termination, and runs as `asInvoker`.
