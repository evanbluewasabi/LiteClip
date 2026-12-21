# Benchmarks

All figures were measured, not estimated, on the reference machine:
- Windows 11 Home build 26300
- NVIDIA GeForce RTX 4060 Ti (NVENC through "NVIDIA H.264 Encoder MFT")
- 32 GB RAM
- one 1920×1080 60 Hz display

Raw output is in `docs/bench/`. Each benchmark is reproducible with `node scripts/gates/run-test.mjs bench <name>` (see TESTING.md).

## Memory ([raw output](bench/memory.txt), [JSON](bench/memory.json))

Each value is the highest of 15–20 one-second samples of LiteClip.exe, taken once the state settled. Buffering rows were sampled after the 60 s replay buffer had filled (65 s of capture). Private bytes include the replay ring, which is committed in full when capture starts.

| State | Working set | Private bytes | GPU dedicated | Target (spec) | Result |
|---|---|---|---|---|---|
| Idle: game mode, waiting for a game | 21.6 MB | 3.1 MB | none | 30–80 MB | well under |
| Standby: desktop mode, not capturing | 21.6 MB | 3.1 MB | none | < 100 MB | well under |
| Capturing 1080p60, 15 Mbps, 60 s | 153.9 MB | 278.6 MB | 63.4 MB | 150–500 MB | within |
| Capturing 1440p60, 25 Mbps, 60 s | 185.3 MB | 391.7 MB | 82.7 MB | 250–800 MB | within |
| Capturing 2160p60, 50 Mbps, 60 s | 272.0 MB | 709.6 MB | 109.6 MB | 500–1200 MB | within |

Notes:
- **Source resolution.** These rows used desktop capture of the 1920×1080 display. The 1440p and 4K rows therefore upscale (with a notice) and include the full 1440p or 4K scaler, encoder and ring, but only 1080p capture surfaces. A real 4K display adds about 2 × 32 MB of capture textures, mostly in GPU memory.
- **Working set** depends on content. A mostly static desktop encodes below the CBR target, so not every ring page is touched. Private bytes (the committed ring plus everything else) is the upper bound.
- **Budget overhead.** The non-ring part of private memory was 138 MB (1080p), 159 MB (1440p) and 246 MB (4K). `src/core/Budget.cpp` now uses these measurements plus about 20% margin for its overhead estimates. The 4K60 240 s configuration is refused in memory mode (estimated 1.9 GB, above the 1536 MB budget) and runs with the disk buffer (integration test `budget_disk_software`).

## 30-minute capture soak ([raw output](bench/soak30.txt), [CSV](bench/soak30.csv))

Setup: desktop capture at 1080p60 with system audio, 60 s replay, run for 30 minutes. Memory was sampled every 10 s, and a clip was saved every 5 minutes; each clip was decoded and checked.

| Measure | Result |
|---|---|
| Private bytes after warm-up / at end / peak | 279.2 / 279.1 / 279.4 MB (change −0.2 MB) |
| Working set range | 96 MB at start (ring not yet touched) to 230 MB (ring fully written) |
| GPU dedicated memory | 55–66 MB, flat |
| Clips saved and verified | 6 of 6, each 60.0–60.7 s (the extra ≤ 1 s is the keyframe start, DECISIONS.md D5) |
| Capture errors, retries | 0, 0 |

A separate 8-hour simulation pushes 1080p60 and 4K60 packet streams through planner-sized rings (integration test `buffer_soak`). Bytes and the packet index stayed bounded, there were no forced evictions, the full 60 s was available throughout, and private memory was flat (142 MB → 142 MB at 1080p, 467 MB → 467 MB at 4K). Real-time 1-, 4- and 8-hour soaks were **not** run.

## Gameplay impact ([raw output](bench/gameplay.txt))

Method:
- The D3D11 test game renders at 1600×900, uncapped, with tearing allowed. It is placed in a fake Steam library so LiteClip detects it, and kept in the foreground.
- Frame rate is averaged per run after the first 6 s.
- Runs alternate without and with LiteClip (A/B/A/B), 30 s each.
- LiteClip captures at 1080p60 with game audio.

There are two GPU-bound profiles:
- **Typical:** a heavy pixel shader at about 157 fps, the range real games run in. The specification's 3–5% target applies here.
- **Extreme:** a trivial shader at about 2,870 fps. Fixed per-second costs dominate a 0.35 ms frame, so this profile is reported only.

| Run (in order) | Typical: without → with | Impact | Extreme: without → with | Impact |
|---|---|---|---|---|
| 1. With compositor frame limit (`MinUpdateInterval`) | 157.6 → 142.3 fps | 9.68% | 2870.8 → 2526.0 fps | 12.01% |
| 2. Plus low GPU thread priority | 157.5 → 142.5 fps | 9.56% | — | — |
| 3. No compositor frame limit, time-based frame throttle | 157.4 → 145.1 fps | **7.80%** | — | — |
| 4. As run 3, capturing at 30 fps | 157.5 → 146.3 fps | 7.12% | — | — |
| 5. Recorded gate run, time-based frame throttle | 157.5 → 145.0 fps | 7.95% | 2877.1 → 2671.3 fps | 7.15% |
| 6. **Final build** (queue draining, [raw](bench/gameplay.txt)) | 157.6 → 145.0 fps | **7.96%** | 2874.9 → 2675.8 fps | 6.93% |

Earlier single-profile runs used only the trivial shader. Before the frame throttle existed they measured 4.77% (at 1,800 fps) and 6.85% (the first recorded gate run). The baseline of that profile later moved from about 1,800 to about 2,870 fps on the same machine, so high-fps results are not comparable across sessions. The heavy profile repeated within 0.2 fps.

Runs 3–5 used a time-based frame throttle. The final build replaced it with queue draining (DECISIONS.md D15) to remove a stale-frame risk. Run 6 measured the final build: the same 7.96%.

**Result: the 5% target is not met.** LiteClip costs this GPU-saturated synthetic game 7.1–8.0% of its frame rate (7.96% for the final build).

What the measurements show:
- **Most of the cost comes from capturing the window, not from LiteClip's encoding.** Halving LiteClip's own GPU work (30 fps instead of 60) saved only 0.7 points. A captured window can no longer be presented by independent flip or overlay, so Windows composites every frame of it; this is inherent to Windows Graphics Capture.
- **Lowering LiteClip's GPU scheduling priority** (`IDXGIDevice::SetGPUThreadPriority(-7)`) made no measurable difference, so it was not kept.
- **The compositor frame limit** (`GraphicsCaptureSession.MinUpdateInterval`) made the impact worse (9.6% vs 7.8%), so it is not used.

Not measured:
- Real games. These are often CPU-bound or frame-capped, and then a GPU-side cost shows up as a smaller FPS loss.
- Exclusive-fullscreen titles.
- Other GPUs.

## Other measured figures (from the integration tests)

| Figure | Value |
|---|---|
| A/V sync after decode (10 flash/beep pairs) | audio 6.0 ms ahead of video, constant |
| Export time, 10 s 1080p60 clip (synthetic content, 0.3 MB) | 10–11 ms |
| Frames dropped, 12.5 s synthetic 1080p60 session | 0–1 of about 750 |
| Concurrent exports during buffering | 2 exports, 0 extra dropped frames, 0 timestamp gaps |
| Hardware encoder selected by default | NVIDIA H.264 Encoder MFT |
| LiteClip CPU time while capturing a game at 1080p60 | 0.9–2.5 s per ~35 s run (about 2–7% of one core) |
