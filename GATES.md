# Gates: LiteClip — lightweight native Windows retrospective clipping app

OWNS: **

Scope: a native C++20/Win32 x64 clipping app (WGC capture, GPU scaling, Media Foundation hardware H.264 + AAC, bounded replay buffer, own MP4 muxer, game detection, hotkeys, tray, dark UI, JSON config) with tests, measured benchmarks and docs, built and verified on this machine.

- [x] G0: this ledger states outcomes that can fail
  CHECK: node %USERPROFILE%/.claude/skills/unlazy/scripts/gate-lint.mjs GATES.md
  EXPECT: LINT OK
  EVIDENCE: automatic-evidence=v1; definition-sha256=5fd5e8ebaba5163f4e9bdef8c2822e9dfb757cf62b21740946328d3809b126fc; exit=0; EXPECT=matched; output-sha256=a7e6fc67a9916aa2d7627c6ecc753317e9ae5ab7a0bacca0ce30b170195a5c9a; output-bytes=532; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G1: the Release build compiles with zero errors, LiteClip.exe is x64 with a static CRT (no VC++ redistributable imports) and imports no networking libraries
  CHECK: node scripts/gates/build-check.mjs
  EXPECT: BUILD-CHECK PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=810a9b250fdf9d1505034628a9e7f4231b9275d958743af7a60d9aa1f7813f0f; exit=0; EXPECT=matched; output-sha256=ad25f2f207fcdaa0fc893925cbe16699add499d0dacc87147e0cc7f353ad6f66; output-bytes=1538; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G2: unit tests pass for buffer eviction, duration and budget math, config validation and migration, state transitions, file naming, hotkeys, game classification, timestamps, JSON, NAL/AVCC conversion and MP4 box structure (at least 80 test cases)
  CHECK: node scripts/gates/run-test.mjs unit
  EXPECT: GATE unit PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=96efee549d4171010d79a9934e2f72547c23153d8d69643cf289e365410d6c2c; exit=0; EXPECT=matched; output-sha256=446468a4c3b60e570123a881d8ee72028a13d827ee636d436ece20db6b79c79f; output-bytes=80; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G3: a hardware H.264 encoder on this machine's NVIDIA GPU is detected and selected by default
  CHECK: node scripts/gates/run-test.mjs integration encoder_detect
  EXPECT: GATE integration encoder_detect PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=1142ba9f9a3dfeeb9f6004b1c9dbef1f8ed535628ca177f94d93a333c48c95c5; exit=0; EXPECT=matched; output-sha256=ea411770d1a3baa709f8acbe17b16179cf983f1f5bbc49f6875da2d4d20a6e62; output-bytes=508; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G4: synthetic 1080p60 video + audio flows through GPU scaler, hardware encoder, replay buffer and exporter into an MP4 that Media Foundation decodes with the requested duration, frame rate, resolution and an AAC track
  CHECK: node scripts/gates/run-test.mjs integration pipeline
  EXPECT: GATE integration pipeline PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=076d32012dfe4b0ccfc60cc36a8a1dc748205782d5c972730fc9e962175f6eb8; exit=0; EXPECT=matched; output-sha256=3b6061425dd0d30c69eca745443fe0cd7ad0218adbd594e81288f66bb7eecc93; output-bytes=1353; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G5: decoded audio and video of an exported clip stay in sync (flash-to-beep offset at most 25 ms, measured after decode)
  CHECK: node scripts/gates/run-test.mjs integration av_sync
  EXPECT: GATE integration av_sync PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=38f59658f2e35f636982373ae6143247de09d8486e5fce834aefe5ec23d2e9e7; exit=0; EXPECT=matched; output-sha256=0f7280d5e1546e84039dfba6a3e44dd2dedd1945f815f54f6ffa21bcfa014774; output-bytes=546; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G6: real Windows Graphics Capture of a window (client area only) and of a monitor produce decodable clips whose pixels match the captured content
  CHECK: node scripts/gates/run-test.mjs integration capture_real
  EXPECT: GATE integration capture_real PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=c9338dfe65541d48e3a990567caad8ed378d813eee64657c0266cceff782c886; exit=0; EXPECT=matched; output-sha256=a8dff1035b113f1e41e959660ba700a08c1125266a82876cd15c674c32de6fd7; output-bytes=907; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G7: clip extraction is keyframe-aware (each clip starts on the keyframe at or before the requested start, at time 0, at most one GOP longer than requested, with no edit-list trim because the Windows MP4 reader ignores edit-list offsets; see docs/DECISIONS.md D5), and exporting twice mid-stream does not interrupt buffering (no PTS gaps)
  CHECK: node scripts/gates/run-test.mjs integration export_concurrent
  EXPECT: GATE integration export_concurrent PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=055524233649b585c19a972a91a257dd4fa3a3b3d9b0b6f0f30f471d0384c7e5; exit=0; EXPECT=matched; output-sha256=4a3d7a15b312bbde142baf7e50f64caeb35bb7580f83a63c5aeb5e61bef7a016; output-bytes=1578; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G8: the replay buffer stays bounded over a simulated 8 hours of 1080p60 and 4K60 packets (bytes, packet count and process private memory)
  CHECK: node scripts/gates/run-test.mjs integration buffer_soak
  EXPECT: GATE integration buffer_soak PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=161ab2e4f2be41ef8ac5766033152b14bf518541a82794c13f8f0087d539e21d; exit=0; EXPECT=matched; output-sha256=a4309bebcaa9230016d98036a87e0085122cb2c7a485e4ffe10e8ab37834d688; output-bytes=1069; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G9: over-budget configurations are rejected with a message in memory mode, accepted with the opt-in disk-backed buffer (which exports a valid clip and deletes its temp file), and the opt-in software encoder produces a valid clip
  CHECK: node scripts/gates/run-test.mjs integration budget_disk_software
  EXPECT: GATE integration budget_disk_software PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=d0b88709a76a6524fda0c2b3a82891af62200cb5360d99df115f536861a4681a; exit=0; EXPECT=matched; output-sha256=12807b3090a7dd7c7b4d918dd04092dfcd792b8a3beda59f9c71785e5520a432; output-bytes=1092; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [ ] G10: end to end in game mode: no capture while a non-game is in the foreground; a fake Steam game is detected, buffered, clipped by the global hotkey into GameName_YYYY-MM-DD_HH-MM-SS.mp4 whose Game track holds the game's sound and whose app track, named after another program, holds that program's sound (plus a Microphone track when a microphone exists), kept recording (video and audio) while another window has focus, paused on focus loss only when that option is on, paused when minimized, cleared when the game exits; the app exits cleanly
  CHECK: node scripts/gates/run-test.mjs e2e game
  EXPECT: GATE e2e game PASS
  EVIDENCE: pending gate-check record; run directly 2026-12-21 04:58 with run-test.mjs e2e game: GATE e2e game PASS (Game, Microphone, Liteclip_testgame and Discord tracks; tones on the right tracks)

- [x] G11: end to end in desktop mode: capture is not active on launch, starts only after the user clicks Enable, Save clip exports Desktop_*.mp4, Pause suspends and resumes, Disable releases capture and clears the buffer, and the next launch starts disabled again
  CHECK: node scripts/gates/run-test.mjs e2e desktop
  EXPECT: GATE e2e desktop PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=2f1d1a3f73621a63a05d7191645baa445ccb152f563e7cbdbe555ba5422cf697; exit=0; EXPECT=matched; output-sha256=67e0cf1ebac04e9b1463e05218497da24bb87913bb3989819a4c1d712ba563df; output-bytes=993; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G12: robustness end to end: a hotkey conflict is reported without crashing, a corrupt config falls back to defaults with a backup and notice, and a second instance does not start a second app
  CHECK: node scripts/gates/run-test.mjs e2e robustness
  EXPECT: GATE e2e robustness PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=dd99294b2ddf27b70ec68dbe3d6514766d75256fee14c24c133cf8c0aa28ebdd; exit=0; EXPECT=matched; output-sha256=b92e3423fbce2fbacd631b6558f2b8f8246ce4a647432f36ff815157c543dcd2; output-bytes=1159; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G13: the main window has every control the spec requires (status, mode, display, resolution, fps, duration, bitrate, audio, mic, folder, hotkey, Save Clip, enable/disable, tray, exit), and a screenshot is saved for review
  CHECK: node scripts/gates/run-test.mjs e2e ui
  EXPECT: GATE e2e ui PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=81509eeae1af06404db1386dabb6d887afa8c72ef0b864dddd8b197407ce5bce; exit=0; EXPECT=matched; output-sha256=cbfd11b0c75657560ca5b4841eac8c1d26bf2d2ca2ff82a1aeb95e3e59cf8764; output-bytes=1021; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G14: measured RAM stays within budget: idle under 80 MB working set, active 1080p60 under 500 MB, 1440p60 under 800 MB and 4K60 under 1200 MB private memory; results are written to docs/BENCHMARKS.md
  CHECK: node scripts/gates/run-test.mjs bench memory
  EXPECT: GATE bench memory PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=60ce335b473ea2ae231dadb892d1c21cfed4b88e86a274dc3297db42a8c91621; exit=0; EXPECT=matched; output-sha256=376480c5af0c38b0ac2e399f93ebad54ab4e85427d53175e5cdfbb77fcfbe4ac; output-bytes=1301; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [ ] G15: synthetic GPU game frame rate drops by at most 5% while LiteClip captures it at 1080p60 (measured, written to docs/BENCHMARKS.md)
  CHECK: node scripts/gates/run-test.mjs bench gameplay
  EXPECT: GATE bench gameplay PASS
  EVIDENCE: pending

- [x] G16: a 30-minute real-time desktop capture soak keeps private memory bounded (growth under 20 MB after warm-up) with no capture errors and every periodic 60 s clip valid
  CHECK: node scripts/gates/run-test.mjs bench soak30
  EXPECT: GATE bench soak30 PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=a862382c8c7b6837264027f02cc9e56b909e6e4c53b1f89832ef074178a73baf; exit=0; EXPECT=matched; output-sha256=fede6092f846443572a6e56492e0195c3fd51c1ed63136257b4b5dea7a81f08d; output-bytes=854; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G17: documentation covers install, build, usage, architecture, decisions, limitations, benchmarks, testing and third-party notices
  CHECK: node scripts/gates/docs-check.mjs
  EXPECT: DOCS-CHECK PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=6c123ccdf57286ff18642e16fb7f46d5d68aea97191863fdaa1bec183383a5b5; exit=0; EXPECT=matched; output-sha256=5ee75c93ba653428a7ce69e1dedb9afb6e31f8c00b235669972f3764af731141; output-bytes=16; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G18: the portable zip contains LiteClip.exe plus docs, and the packaged exe starts and exits cleanly from a fresh folder
  CHECK: node scripts/gates/package-check.mjs
  EXPECT: PACKAGE-CHECK PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=6316de7122a495e55076c350b4f7b69b71d6e7531eacf29b12b653c8babba6c2; exit=0; EXPECT=matched; output-sha256=98f9440d2b8ea3e407d4b0f3ae3aa88b5bd8bc5e329f69f53b1406adec5ffdf0; output-bytes=706; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [ ] G22: the clip editor exports a trimmed and cut clip with the microphone muted and the game at 150% as a new <name>_edited.mp4 (Mix + Game + Other apps, no Microphone track, exact length and frames, frames and beeps from the right source times), never modifies or overwrites the original, honors cancel, and the small preset stays under 10 MB
  CHECK: node scripts/gates/run-test.mjs integration editor_export
  EXPECT: GATE integration editor_export PASS
  EVIDENCE: pending

- [ ] G23: the real Clips window, driven off-screen without ever becoming the foreground window, shows a row per audio source, mutes the microphone, trims with keys, undoes and redoes a volume change, exports a file without the microphone at the trimmed length, and lists the new clip in the gallery
  CHECK: node scripts/gates/run-test.mjs integration editor_ui
  EXPECT: GATE integration editor_ui PASS
  EVIDENCE: pending

- [ ] G24: each app is recorded on its own full-volume track named after it (a silent app gets none, a late app's track starts late), and the playable mix applies the saved app volumes (50%, 150%, muted), including a change made while recording
  CHECK: node scripts/gates/run-test.mjs integration app_tracks
  EXPECT: GATE integration app_tracks PASS
  EVIDENCE: pending

- [ ] G25: on real devices, the apps with audio sessions are found (never LiteClip itself) and a per-process capture client opens for each, without playing any sound
  CHECK: node scripts/gates/run-test.mjs integration app_capture_real
  EXPECT: GATE integration app_capture_real PASS
  EVIDENCE: pending

- [x] G26: clips can be deleted from the gallery (bin on hover, Del, the Delete button, a multiple selection with one confirmation) and from the editor (Delete clip); No keeps the clip, Yes moves only the selected clips to the Recycle Bin, and no window of the test ever takes the foreground
  CHECK: node scripts/gates/run-test.mjs integration gallery_delete
  EXPECT: GATE integration gallery_delete PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=28b5f011a322d0012f7d0dc9f99716b522a9f7b5015b0d57248f1d8221385b63; exit=0; EXPECT=matched; output-sha256=edc1d7442e34eeac9bd7643b15899f05f4dfad5b971f9e592cc88de891befc1b; output-bytes=1175; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G27: the clip-saved sound decodes any Windows-supported file to a playable in-memory WAV, cut at 10 s, refuses missing and non-audio files with a message, and its settings round-trip (part of the unit suite)
  CHECK: node scripts/gates/run-test.mjs unit
  EXPECT: GATE unit PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=96efee549d4171010d79a9934e2f72547c23153d8d69643cf289e365410d6c2c; exit=0; EXPECT=matched; output-sha256=32e31d4cfd10a1d2ea56f7578c0d61fbd02d9fa7cd61ac4fda2f7562c8f03670; output-bytes=80; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G28: a saved clip shows LiteClip's own pop-up instead of a Windows notification: "the last N minutes/seconds" wording, slides in from the left edge at the top left without crossing it, holds (restarting for a second clip), slides out to the left and hides; topmost, click-through, never activated or foreground, excluded from capture
  CHECK: node scripts/gates/run-test.mjs integration toast
  EXPECT: GATE integration toast PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=57f106157b82e2e7b206564a6f02d98d5b314fbfdb4ac69463d4d29bddfde6f1; exit=0; EXPECT=matched; output-sha256=44d66a8e2e4eb20551066d3606b7fad13160cedc3a12db1b203b1adf1cee489b; output-bytes=964; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G29: the installer installs per user without admin rights (exe identical to the release build, docs, Start menu shortcut, Settings > Apps entry with the version) and uninstalls completely, leaving the user's settings and a running LiteClip alone in test mode
  CHECK: node scripts/gates/installer-check.mjs
  EXPECT: INSTALLER-CHECK PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=c4e034e90f1db2e83882dd423fa9402f760642ca11d6e80ebae97cd97c0f09b7; exit=0; EXPECT=matched; output-sha256=7b6adc2b270435373b6bc54e00f4c9ad40577cb6e2967a0f37671b4930402407; output-bytes=673; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=ba142fb80935/38 entries

- [x] G30: every start ends in something visible: first start and Setup show their windows, a second start hands over, a frozen copy leads to a message, a closing copy is waited for, a crash shows a message and writes crash.log
  CHECK: node scripts/gates/startup-check.mjs
  EXPECT: STARTUP-CHECK PASS
  EVIDENCE: automatic-evidence=v1; definition-sha256=f2f51ff4d7b4d695fd1bbd2ff898ae65be7f7f36ba29a22c6933bbd233eb0e88; exit=0; EXPECT=matched; output-sha256=bf919533b8c40981963b0b1c9fdf17ce361dd0f193745db445c98fd3626d3620; output-bytes=361; shell=C:\WINDOWS\system32\cmd.exe; cwd=%USERPROFILE%\LiteClip; path=7e9313d5b430/39 entries

- [ ] G19: the dark-mode UI screenshot is legible, uses native controls and has no clipped or overlapping controls (human review of the saved screenshot)
  EVIDENCE: pending

- [ ] G20: compatibility with real titles (Roblox, Minecraft Java/Bedrock, DirectX/OpenGL/Vulkan games, exclusive fullscreen) is tested in real play sessions
  EVIDENCE: pending

- [ ] G21: 1-, 4- and 8-hour real-time capture soaks keep memory bounded
  EVIDENCE: pending

ABANDON: G20 Real play sessions of Roblox, Minecraft Java/Bedrock, OpenGL/Vulkan and exclusive-fullscreen titles need those games installed and a person playing them; neither was available to the agent. Partial evidence only: a real Steam game (Megabonk) in the foreground was classified as a game by its steamapps path and reached STATE BUFFERING in this session's test logs. Handoff: the user plays each title with LiteClip and saves a clip.
ABANDON: G21 Real-time 1-, 4- and 8-hour soaks (13 hours total) do not fit this session. The 30-minute real-time soak (G16) and the 8-hour simulated buffer soak (G8) passed. Handoff: run build\release\liteclip_e2e.exe bench_soak --minutes 60, then 240, then 480 (the gate runner only wraps the 30-minute soak).
