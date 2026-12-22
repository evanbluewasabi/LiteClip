# Design decisions

Each entry records what was chosen, the alternatives, and the reason. Where a measurement decided the question, it is cited.

## D1. Windows Graphics Capture rather than DXGI Desktop Duplication or hooks
WGC captures a single window, even when it is covered, through a supported public API. Desktop Duplication can only capture whole outputs, so capturing "only the game" would mean cropping a monitor image, which can include overlapping windows. Present hooks (DLL injection) are excluded by the specification and trip anti-cheat systems.

Cost: games in true exclusive fullscreen may be capturable only as a monitor. This is listed in LIMITATIONS.md.

## D2. Media Foundation hardware MFTs rather than vendor SDKs (NVENC, AMF, QSV directly)
One code path reaches NVENC, AMF and Quick Sync through the MFTs that the drivers register. Nothing is redistributed, and the vendor SDK licenses do not apply. The encoder is chosen by the capture adapter's LUID, so frames never cross GPUs. Measured on the reference machine: "NVIDIA H.264 Encoder MFT" is selected by default (integration test `encoder_detect`).

## D3. Keep compressed packets, not raw frames
At 1080p60, 60 s of raw NV12 frames is about 11 GB, while compressed at 15 Mbps it is about 112 MB. The ring holds encoder output. Saving a clip copies packets into an MP4 without re-encoding.

## D4. Own MP4 muxer rather than the Media Foundation Sink Writer
The Sink Writer only accepts samples in real time order and cannot write a file from packets already encoded and buffered. It also re-times samples and would need a second pipeline per export. The muxer is about 500 lines, writes the moov box first (fast start), and is covered by unit tests and an independent box-structure check (`Mp4Inspect`). Every export is re-parsed before it is given its final name.

## D5. Clips start on a keyframe, not trimmed with an edit list
The specification allows trimming by keyframe or by edit list. The first implementation trimmed to the exact requested start with an edit list (`elst` media_time). Decoding those clips with the Windows Media Foundation MP4 source (integration test `pipeline`) showed the problem:
- it reported the edited duration (10.000 s)
- but presented every frame from the keyframe onward (630 frames instead of 600)

The Windows MP4 reader ignores the edit-list offset, so audio and video would disagree with what other players show. Clips therefore start on the keyframe at or before the requested time. With a 1 s GOP they are at most 1 s longer than asked. Edit lists are still used for one safe case: an empty edit that delays an audio track starting after the video.

## D6. 1-second GOP, no B-frames, CBR
- A short GOP bounds the extra length added by D5 and keeps buffer eviction granular.
- No B-frames means decode order equals presentation order, so no `ctts` box is needed and timestamps stay simple.
- CBR makes the buffer size predictable (D8).

At 15 Mbps for 1080p60, the quality cost of a 1 s GOP is small compared with the gain in correctness.

## D7. One QPC clock for audio and video
Video frames are stamped from a pacing counter on the session clock (QPC minus paused time), and audio packets are placed by their QPC capture position. Both therefore share one timeline, and pauses remove the same span from both. Measured after decoding: audio is 6 ms ahead of video, constant over 10 flashes and beeps (integration test `av_sync`, tolerance 25 ms).

## D8. Budget by formula, validated before capture starts
The ring size is bitrate × (duration + GOP + 1 s) / 8 × 1.25, plus a per-resolution overhead estimate. If the total exceeds the 1536 MB budget, the setting is refused in the UI with an explanation, and the engine refuses it as well. The fix the user is offered is the opt-in disk buffer. Memory is never exceeded silently. The ring is committed in full at start, so memory use is flat afterwards. An 8-hour simulated soak confirms the planned capacity never forces an early eviction.

## D9. Disk buffer as a delete-on-close temp file
With `FILE_FLAG_DELETE_ON_CLOSE` and `FILE_ATTRIBUTE_TEMPORARY`, buffered gameplay cannot outlive the process, even after `TerminateProcess`. The E2E robustness scenario verifies this by killing LiteClip mid-capture. The file is capped at 32 GB.

## D10. Event-driven detection with a conservative classifier
Foreground changes come from WinEvent hooks rather than polling. The classifier only says "game" on positive evidence:
- an explicit user entry
- a known executable
- the store install layout
- the Minecraft Java window signature

A deny list (launchers, browsers, Discord, IDEs, Roblox Studio) is checked first. A missed game can be added in one click, while a false positive would record something private, so recall is traded for precision.

## D11. No CPU fallback unless allowed
The specification ranks gameplay performance above video quality. A silent switch to software x264-class encoding could cost a game 10–30% of CPU. If no hardware encoder exists, LiteClip shows an error that names the software-encoder option.

## D12. Win32 UI with native controls, dark theme through documented attributes
Native controls give accessibility, keyboard navigation and high-DPI behavior for free and keep idle memory low. Dark mode uses:
- `DWMWA_USE_IMMERSIVE_DARK_MODE` for the title bar
- the `DarkMode_Explorer` and `DarkMode_CFD` visual-style classes through `SetWindowTheme`
- custom painting only for accent buttons and checkbox labels

No undocumented uxtheme ordinals are used.

## D13. Static CRT, no installer
A single portable exe that runs without the VC++ redistributable meets the portable-distribution requirement. The build check verifies that the exe imports no CRT DLLs and no networking DLLs.

## D14. Snapshot delayed 300 ms after the hotkey
Audio capture and mixing deliver packets about 100 ms behind real time, so a snapshot taken at the instant of the key press would end with a silent tail. The controller waits 300 ms, then ends the clip where both tracks have data. The key press is still the last moment in the clip.

## D15. Keep only the newest queued frame; no compositor frame limit
When a game presents faster than the capture handler runs, frames queue in the frame pool. The handler drains the queue and copies only the newest frame. That is one GPU copy per burst, and the copy is never stale.

A time-based throttle (dropping frames that arrive within half an output period of the last copy) was tried and removed. It could keep a stale frame when a game paused right after a dropped frame. The measurements also showed that copies are not the main cost: capturing at 30 fps instead of 60 saved only 0.7 points of frame rate.

Two other options were measured and rejected (BENCHMARKS.md):
- `GraphicsCaptureSession.MinUpdateInterval` (Windows 11 24H2) made the impact worse, 9.6% instead of 7.8%.
- A lower GPU scheduling priority (`SetGPUThreadPriority(-7)`) made no measurable difference.

## D16. Keep recording an unfocused game by default
The specification paused capture whenever the game lost focus. In use, that dropped gameplay when a notification, the volume flyout or a second monitor took focus, and each pause cut the game audio (see D17). Window capture records only the game window's own content, even when other windows cover it, so recording it in the background exposes nothing else on screen. Capture therefore continues while the game is unfocused, and pauses only when it is minimized (a minimized window has no picture). "Pause when the game is in the background" restores the original behavior. A different game coming to the front still replaces the capture target.

## D17. Reopen audio clients on resume
A per-process loopback client that is stopped and started again (`IAudioClient::Stop`, then `Start`) delivers no more audio, so every clip after the first pause was silent. Pausing now releases the audio clients and resuming opens new ones. The integration test `audio_pause_resume` plays a beep in a separate process and checks that every second of a clip with two pauses has audio.

## D18. No maximum replay length
The replay length was capped at 30 minutes and the disk buffer at 32 GB. Both caps were arbitrary, so they were removed. The real limits remain:
- the 1.5 GB memory budget (a longer memory buffer is refused, and the disk buffer is offered instead);
- free space on the disk buffer's drive, with 2 GB always left free;
- the in-memory packet index, which counts against the memory budget even in disk mode and allows about 90 hours at 1080p60.

The MP4 writer already writes 64-bit chunk offsets and a 64-bit `mdat` size, so clips over 4 GB are valid. The minimum is 1 second.

## D19. One mixed track plus hidden per-source tracks
Muting your microphone in one clip, after the fact, needs the microphone on its own track. A clip with only separate tracks would play only the first one in most players and on upload sites, though. Each clip therefore has the mix (enabled, played everywhere) and then one disabled, named track per source. The cost is the extra AAC tracks: 128 kbps each, about 1 MB per minute per source, which is small next to 15 Mbps video.

## D20. Microphone and other apps' audio on by default (changes the specification)
The specification had the microphone off and game mode capturing only the game's audio. The user asked for all audio, in the game and outside it, and for the microphone to always record, with muting done per clip in the editor. Both are now on by default, and the settings still let you turn either off. Because the microphone is a separate track, recording it by default costs nothing you cannot undo: mute it in the editor and it is not in the exported file. Existing settings files are migrated to the new defaults once (config version 2).

## D21. Editing writes a new file and re-encodes
Exporting re-encodes the video with the hardware encoder rather than copying packets. Cutting at any frame (not only at the 1-second keyframes), changing the resolution and applying volume all need decoding. The original clip is never modified or replaced; the export is a new `<name>_edited.mp4`, and the editor refuses to write over its own source file.

## D22. Custom gallery and timeline controls
The card grid and timeline are small owner-drawn Win32 controls (GDI, double-buffered) rather than a list view or a web view. This keeps the app native, with no extra runtime, and lets the timeline draw waveforms, kept and removed parts and the playhead in one pass. The design follows the common clip-gallery layout (cards with thumbnails, search and filters above, an editor with preview, transport and a multi-track timeline) without copying any product's look.

## D23. Reading audio tracks by MP4 track id
Media Foundation's MP4 source orders a multi-track file's streams in its own way (for a five-track LiteClip clip it reported them in reverse) and exposes neither the track id nor the `hdlr` name. The editor therefore finds tracks with `Mp4Inspect` (names, ids, sample offsets), reads their samples itself and decodes them with the system AAC decoder MFT. Media Foundation's Source Reader is still used for video, and for audio in files without named source tracks.

## D24. Thumbnails decoded by LiteClip, not the shell
The shell's video thumbnail extractor depends on Explorer's thumbnail cache and handlers and returned nothing for some valid clips. The gallery decodes one frame per clip itself (about 2 s in), on a background thread, so thumbnails work for every clip the editor can open.

## D30. Every start ends in something visible
People reported that LiteClip did not open and showed nothing. One cause was in LiteClip: when another copy held the single-instance mutex but had no usable window (frozen, or still closing), a new start exited silently, also as administrator. A new start now checks that the running copy answers, waits up to 10 seconds for one that is closing and then takes over, and otherwise says that the running copy is not responding. Startup exceptions and crashes show a message and leave `logs\crash.log` or a log line. `startup-check.mjs` tests this and Setup's visible wizard on a hidden desktop. Blocking by Windows (unsigned file) happens before LiteClip runs and can only be solved by code signing.

## D29. The window's X hides LiteClip; only Exit quits
The user asked that closing the window never quit LiteClip: a replay buffer is only useful while it keeps running, and closing a window by habit silently stopped it. The X button and Alt+F4 now always hide the window to the notification area (the former "Close to the notification area" option is gone; the setting is ignored in old config files). LiteClip quits only from the tray icon's Exit command, when Windows signs out or shuts down (WM_ENDSESSION), or when it is ended in Task Manager. The first time per run that the window is hidden, a one-time hint says where LiteClip went.

## D28. Inno Setup installer, per user
The user wanted an installer to share LiteClip. Inno Setup (free, widely used, no runtime needed) builds one self-contained Setup.exe with the familiar wizard and a proper uninstall entry. The install is per user (`PrivilegesRequired=lowest`, `%LOCALAPPDATA%\Programs\LiteClip`) because LiteClip needs no administrator rights, and an admin prompt is a reason people refuse to install something sent by a friend. Setup closes a running LiteClip with its tray Exit command (Restart Manager cannot close a tray app cleanly) before replacing it. Uninstall removes the startup entry, keeps clips always, and asks before removing settings and logs. The installer is unsigned (a code-signing certificate is a paid identity check), so SmartScreen warns on first run. The user's chosen save sound is not part of the installer: it lives in their own data folder, and the save sound is off for new users.

## D27. Own pop-up instead of Windows notifications
The user asked for no Windows notification and a pop-up at the top left that slides out to the left. Windows notifications appear at the bottom right, stay in the notification center and can steal attention; the pop-up is a layered, topmost, click-through window that is never activated, so the game keeps focus and input. It slides out of the monitor's left edge by showing only the part of the card right of that edge, so it never shows up on a monitor to the left. `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)` keeps it out of desktop-mode clips (window-mode clips record only the game window anyway). The animation runs on a 10 ms UI timer for about 0.5 s in total, and moves a small window without redrawing it, so its cost while gaming is negligible. The tray balloon remains only for "LiteClip is still running" after closing to the tray.

## D26. Deleting goes to the Recycle Bin; the save sound is the user's file
Every delete in the gallery or editor (one clip, a multiple selection, or the clip open in the editor) moves files to the Recycle Bin after one confirmation, never a permanent delete, so a mistaken click can be undone. The save sound is played from memory with PlaySound after decoding the user's file once with Media Foundation (any format Windows decodes), cut at 10 seconds; the chosen file is copied into LiteClip's data folder so moving or deleting the original (for example from Downloads) does not break it. LiteClip ships no sound of its own and the save sound is off until the user picks one. The sound comes from LiteClip's process, which per-app capture never records.

## D25. One track per app, with saved volumes
The user asked for one audio row per app (Spotify, Discord, a browser) and for saved levels, such as Spotify lowered, Discord boosted and Firefox muted. Each app is therefore captured with its own process-loopback client and recorded at full volume on its own track; the saved volumes are applied only to the playable mix and used as the editor's starting values. A saved volume can never lose audio: any app can be turned back up in the editor. This replaces the single "Other apps" track (exclude-mode loopback) when process loopback exists.

Choices:
- An app gets its track on its first sound, not when its session appears, so the many apps that keep a silent session (browsers, chat apps) add nothing to a clip.
- Apps are grouped by executable name up their process tree, because Discord, browsers and Spotify play from helper processes. A tree that contains the game is never used, so the game is never recorded twice.
- Audio routers (Voicemeeter and similar) are skipped because their output is other apps' sound again, which would be doubled in the mix. On the development PC, Voicemeeter produced no audio through the shared mixer anyway.
- At most 8 named app tracks (96 kbps each), then one shared "Other apps" track, so the buffer budget stays bounded.
- Saved volumes are keyed by executable name for recording, and matched by track name in the editor, because clips store only track names.
