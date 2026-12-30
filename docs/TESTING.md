# Testing

All test programs are built with the Release preset (`LITECLIP_BUILD_TESTS=ON`, the default) into `build/release`. Each prints its measured values and ends with `RESULT PASS` or `RESULT FAIL`; the exit code is 0 only on PASS. The gate runner wraps them:

```
node scripts/gates/build-check.mjs                     # build + binary checks
node scripts/gates/run-test.mjs unit
node scripts/gates/run-test.mjs integration <name>
node scripts/gates/run-test.mjs e2e <scenario>
node scripts/gates/run-test.mjs bench <memory|gameplay|soak30>
```

Tests use their own temporary data and clip folders under `%TEMP%\liteclip-it` and `%TEMP%\liteclip-e2e`. They never touch your settings or `Videos\Clips`. Clips that contain your screen (desktop and monitor capture tests) are deleted as soon as they have been checked.

## Unit tests: `liteclip_unit` (141 cases)

| File | Covers |
|---|---|
| test_json | parser and serializer, Unicode escapes and surrogates, BOM, depth and size limits, malformed input |
| test_config, configstore | defaults, validation with fallback, migration, corrupt and newer files, a locked file is never overwritten, save and load, saved app volumes (round trip, case-insensitive keys, invalid and out-of-range entries, never a pipeline restart) |
| test_state | lifecycle transitions, refused jumps, error recovery, session ownership |
| test_hotkey | parse, format, validation rules, hotkey-control conversion |
| test_naming | spec format, sanitizing, reserved and empty names, truncation, Unicode, unique names that never overwrite, partial-file names |
| test_budget | bitrate table, 30 fps rates, ring sizing, budget and disk limits, duration range, low free memory |
| test_buffer, bytestore | app tracks added while recording are kept, eviction by time, keyframe-aligned snapshots, byte and index capacity limits, overwrite detection, a simulated multi-hour soak, file-backed store cleanup |
| test_nal | start codes, Annex B to AVCC, SPS dimensions with cropping (bit-exact RBSP writer), keyframe detection, avcC layout |
| test_mp4 | fast-start structure, sample sizes, edit-list duration, leading empty edit, failure handling, inspector rejects truncated or inconsistent files and box sizes that overflow |
| test_classifier | Roblox vs Studio, Minecraft, Steam, Epic, Battle.net, Riot, Xbox app, deny list, user rules, helper executables |
| test_time | exact frame times, rescaling, AAC config, session clock pause accounting |
| test_mixer | summing, gap padding at the true position, jitter, overlap, stalled sources, bounded ring, clamping, per-source output, inputs added and reused while running |
| test_audioapps | process-tree membership (with parent-id cycles), grouping an app's helper processes into one tree, WebView2 hosts, never a tree containing the game, audio routers skipped |
| test_edit | the edit model: whole clip at start, trim, split and delete, time mapping across cuts, edge drags clamped between parts, trim start/end across cuts, undo/redo and gestures |
| test_sound | the clip-saved sound: config round trip (off keeps the file, relative paths refused), a WAV decoded to a playable in-memory WAV of the right length, the 10 s cut, missing and non-audio files refused with a message, a failed load keeps the previous sound. With `LITECLIP_TEST_SOUND=<file>` it also decodes a real file (an MP3 on the development PC: 0.77 s) |
| test_library | game name from file names (including `_edited` copies), search, sorting, folder scan skipping partial and other files, favorites that persist and follow renames, rename that never overwrites |

## Integration tests: `liteclip_integration <name>` (real GPU, encoder and decoder)

| Name | What it proves |
|---|---|
| encoder_detect | a hardware H.264 MFT is enumerated for the adapter and selected by default |
| pipeline | a synthetic 1440p source scaled to 1080p60 with audio gives an MP4 that Media Foundation decodes. Checks: 1920×1080, 60 fps, every buffered frame presented, duration equal to the clip span, AAC 48 kHz stereo covering the clip. A 4:3 source into 16:9 output is pillarboxed with black bars |
| av_sync | white flashes and 1 kHz beeps at the same instants are found after decoding. The audio-minus-video offset must stay within ±25 ms (measured: −6 ms) |
| capture_real | real WGC capture of a test window: client area only (no title bar or border), live content changes. Monitor capture shows the window at its mapped position. A window with `WDA_EXCLUDEFROMCAPTURE` is refused |
| export_concurrent | two exports during live buffering: no frame-drop spike, no timestamp gaps. Each clip starts on a keyframe at time 0, its duration equals the span, and its first frame has the expected content |
| buffer_soak | 8 simulated hours of 1080p60 at 15 Mbps and 4K60 at 50 Mbps through planner-sized rings: bytes and index bounded, no forced evictions, the full 60 s always available, private memory flat |
| editor_export | a clip recorded with Game, Other apps and Microphone tracks (distinct beeps) is edited: trimmed to 1–10 s, 4–6 s cut, microphone muted, game at 150%. Checks: original unchanged, `_edited.mp4` name, valid fast-start MP4 with Mix + Game + Other apps and no Microphone track, 1280×720, exactly 7 s and 210 frames, every frame's color matches the mapped source second, game beeps present at the right times, mix level matches 150%, the result can be edited again, the small preset stays under 10 MB with one track, a cancelled export leaves no files, and the source cannot be overwritten |
| editor_ui | the real Clips window in `liteclip_clipsui` (a test host without capture), off-screen and never activated, driven with window messages: opens a 3-track clip, shows a row per source, mutes the microphone, trims the start with the L and I keys, sets/undoes/redoes a volume, exports, checks the exported file (Mix + Game + Other apps, length matches the trim, original unchanged), returns to the gallery and finds both clips. A watcher polls every 10 ms that the window never becomes the foreground window |
| toast | the saved-clip pop-up: duration wording (20 minutes, 1 minute 23 seconds, 45 seconds, 1 second), the card renders at 150% scale with transparent rounded corners, and a real pop-up placed in a work area beyond the desktop (nothing on screen) is topmost, click-through, never activated and excluded from capture. Sampled every ~5 ms: it slides in from the left edge, never crosses that edge, stays still at the margin (a second clip saved meanwhile changes the text and restarts the wait), slides out to the left and hides, and is never the foreground window. `liteclip_clipsui --toast-shot <png> [--dpi N] [--error]` renders the card over a backdrop for review |
| gallery_delete | the real Clips window off-screen, driven with window messages: 5 clips; Del on the first clip answered No keeps it, answered Yes moves only that clip to the Recycle Bin; Select all turns the Delete button into "Delete 4 clips" (Edit off) and one confirmation deletes all four; the editor's **Delete clip** deletes the open clip and returns to the gallery. The host keeps its confirmation boxes off-screen and inactive, the test answers them, and a watcher polls every 10 ms that no window of the test takes the foreground. The deleted test clips (a few MB) end up in the Recycle Bin |
| app_tracks | synthetic apps (Spotify, Discord, Firefox, a silent app and one that starts at 4 s) with saved volumes 50%, 150% and muted. Checks by tone analysis of the decoded clip: tracks are Mix, Game and one per app that played, named after it; the silent app has no track; the mix has Spotify at 50%, Discord at 150% and no Firefox; muting Spotify while recording removes it from the mix from then on; each app's own track is at full volume and holds only that app; the late app's track starts when it first played |
| app_capture_real | real devices, nothing played: the apps with audio sessions on this PC are found (never LiteClip itself, with names and keys), a repeated scan costs only milliseconds, a per-process client opens for each, and a temporary clip (deleted at once) has a track per app that made a sound. Prints the app list and each track's level |
| budget_disk_software | 4K60 at 50 Mbps for 240 s is refused in memory mode with an explanation. With the disk buffer it buffers, saves a 4K clip and deletes its temp file. The opt-in software encoder produces a valid clip and is refused without the opt-in |

## End-to-end: `liteclip_e2e <scenario>` (drives the real LiteClip.exe)

The driver starts `LiteClip.exe --config-dir <temp>`, sends commands as WM_COMMAND, sends the hotkey with `SendInput`, and follows the `STATE …` lines in LiteClip's log.

| Scenario | What it proves |
|---|---|
| game | Nothing is captured while a non-game is in front. A copy of the test game inside `SteamLibrary\steamapps\common\Lumen Rally` is detected and buffered. The global hotkey saves `Lumen_Rally_YYYY-MM-DD_HH-MM-SS.mp4` at the window's native size, with the game's own audio. While it runs, a second (minimized, unfocused) program beeps at 1000 Hz: the clip's Game track has the game's 440 Hz beep and not the other app's, that program's own app track (named after it) has the 1000 Hz beep and not the game's, and a Microphone track is present when the PC has a microphone. By default focus loss keeps recording: a clip saved while the game is in the background has no frame gap and has game audio in its last 5 s. With "Pause when the game is in the background" on, focus loss pauses and refocus resumes. Minimize pauses; restore resumes. Exiting the game clears the buffer and returns to waiting. Save with nothing captured writes nothing |
| desktop | Desktop mode starts disabled and only starts on Enable. Save writes `Desktop_…mp4` at 1080p. Pause and resume work, Disable clears the buffer, and the next launch is disabled again |
| robustness | A hotkey taken by another app is reported and the app keeps working. A corrupt config is reset with a backup. A newer-version config is never overwritten. A second instance hands over and exits. Leftover partial exports are removed while existing clips are untouched. A killed process leaves no buffer file |
| ui | Every control is present and reachable with Tab. Preset lists have the specified entries. The window is Per-Monitor-V2 DPI aware and the tray icon exists. Close-to-tray hides the window and keeps running; launching again restores it. Launch at startup is off by default. A screenshot is saved for review |

The game and ui scenarios, and the gameplay benchmark, bring windows to the front and send key presses. Do not type while they run.

## Benchmarks (results in BENCHMARKS.md, raw output in docs/bench)

| Name | Method |
|---|---|
| memory | Working set, private bytes and dedicated GPU memory of LiteClip.exe: idle in game mode, standby in desktop mode, and desktop capture at 1080p60, 1440p60 and 2160p60 with a 60 s buffer, measured after the buffer is full |
| gameplay | Frame rate of the D3D11 test game (`--load 64`, 1600×900, uncapped) without and with LiteClip capturing it at 1080p60, alternating A/B/A/B for 45 s each (first 8 s discarded) |
| soak30 | 30 minutes of 1080p60 desktop capture with a 60 s buffer: memory every 10 s, a clip every 5 minutes (each decoded and checked for 60 s length), no errors |

The test game (`liteclip_testgame.exe`) is a small D3D11 program with a tunable pixel-shader load, optional quiet audio (`--tone` sets its frequency), and per-second FPS logging. `liteclip_clipsui.exe` hosts the Clips window alone (`--folder`, `--open`, `--offscreen`, `--shot <png>`, `--app-volumes Spotify=50,Firefox=mute` for the editor's starting values, `--app-volumes-dialog` for the settings dialog, never activated), for the editor_ui test and for screenshots.

## Startup: `node scripts/gates/startup-check.mjs`
Runs on a separate hidden desktop, so nothing appears on screen. It checks that a first start shows the window, a second start hands over to the first, a frozen copy leads to a message, a copy that is still closing is waited for, a crash shows a message and writes `crash.log`, and Setup shows its wizard. LiteClip 1.0.1 fails the frozen, closing and crash cases. It cannot test blocking by Smart App Control, SmartScreen or antivirus programs on other PCs.

## Installer: `node scripts/gates/installer-check.mjs`

Builds `dist/LiteClip-<version>-Setup.exe`, installs it silently (`/VERYSILENT /TESTMODE=1`) into a fresh temporary folder and checks: `LiteClip.exe` identical to the release build, readme, docs and uninstaller present, the Settings > Apps entry (name, version, location), the Start menu shortcut. Then it uninstalls silently and checks the files, entry and shortcut are gone. `/TESTMODE=1` keeps Setup from closing a running LiteClip or touching the startup entry, and the check confirms the user's settings file is unchanged and a running LiteClip keeps running. It refuses to run when LiteClip is installed on the PC (it would replace that install). Closing a running LiteClip during a real upgrade uses the same tray Exit command the end-to-end tests use.

