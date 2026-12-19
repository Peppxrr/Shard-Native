# Benchmarks

All numbers come from one PC: Ryzen 7 7800X3D, RTX 4070 Ti (driver 32.0.16.2147), 64 GB RAM, Windows 11, a 2560x1440 display at 125%. Yours will differ; the scripts named below measure it.

## Old app baseline (Electron 0.1.17)

Read from an installation in daily use: window hidden or in the background, replay buffer running.

| Measure | Value |
| --- | --- |
| Installed size | 399.8 MB |
| UI processes | 5 |
| UI private memory | 632 MB (156 + 10 + 13 + 101 + 352) |
| UI working set | 305 MB |
| Core processes | 3 (core, supervisor, relay) |
| Core private memory, replay running | 416 MB (389 + 14 + 13) |

These are single readings of a session that had been up for days, not controlled runs.

## Native app (0.2.0)

Medians of five runs of `scripts/benchmark-app.ps1` with an idle PC: fresh start, own data folder, desktop capture at 2560x1440 and 60 fps with the replay buffer on, measured for 10 s after 8 s. CPU is in percent of one core.

| Measure | Window open | In the tray | Old app |
| --- | ---: | ---: | ---: |
| Start to visible window | 366 ms | | |
| UI processes | 1 | 1 | 5 |
| UI private memory | 84 MB | 72 MB | 632 MB |
| UI working set | 73 MB | 3 MB | 305 MB |
| UI CPU | 0.6 % | 0 % | |
| Core processes | 2 | 2 | 3 |
| Core private memory, replay running | 485 MB | 485 MB | 416 MB |
| Core working set | 266 MB | 266 MB | |
| Core CPU | 2.2 % | 1.3 % | |
| All private memory | 569 MB | 557 MB | 1048 MB |

The interface needs less than a seventh of the memory. The core does not: about 320 MB of it belong to the NVIDIA driver, for an encoder session with two B-frames at this size, which the old app had too. The old core's reading is from another session with other settings, so the two core numbers only say that they are in the same range.

| Size | Native | Old app |
| --- | ---: | ---: |
| Installed | 126.4 MB | 399.8 MB |
| of which program files | 86.4 MB | |
| Installer | 42.2 MB | |
| Update package | 35.0 MB | |

The installed size includes Velopack's kept copy of the package and its updater. FFmpeg is 66.7 MB of the program files.

## Export (shard-export)

Source: 60 s of 1080p60 H.264 at 16 Mbps with two AAC tracks. "Old" is the old app's FFmpeg command lines rebuilt from `app/src/main/export.ts` and run with the same FFmpeg 9.0.1; the old app never recorded export timings. Medians of three runs of `scripts/benchmark-export.py` with an idle PC; peak commit is the worker's.

| Case | Way | Wall | CPU time | Peak commit | Output |
| --- | --- | ---: | ---: | ---: | ---: |
| Trim only | old (re-encode) | 7.15 s | 7.94 s | 705 MB | 170.3 MB |
| Trim only | new, smart render (copy, re-encode only to the next keyframe) | 1.87 s | 7.80 s | 364 MB | 115.1 MB |
| Trim only | new, forced GPU | 7.48 s | 3.64 s | 506 MB | 170.3 MB |
| 10 MB target | old | 43.7 s | 48.9 s | 706 MB | 11.6 MB, over the limit after 6 tries: the export fails |
| 10 MB target | new, GPU path | 16.2 s | 5.55 s | 730 MB | 7.5 MB in 3 tries |
| 720p | old | 4.41 s | 16.3 s | 573 MB | 69.9 MB |
| 720p | new, GPU path | 4.39 s | 3.42 s | 453 MB | 71.3 MB |

Where every picture is encoded again, the encoder chip sets the pace: plain re-encodes take as long as before and cost between a ninth and a half of the CPU time. The gains in time come from not encoding what can be copied, and from an attempt that stops as soon as its file is over the limit.

## Playback and previews (shard_media)

`test_player --speed` and `test_reader --speed`. The old app played clips in Chromium's `<video>`; no comparable figures exist.

| Decode | Size | Seek p50 | Seek p95 | Playback CPU (one core) |
| --- | --- | ---: | ---: | ---: |
| D3D11VA | 1080p60 | 29.8 ms | 76.5 ms | 0.2 % |
| D3D11VA | 1440p60 | 33.4 ms | 119.7 ms | 0.4 % |
| Software | 1080p60 | 53.2 ms | 111.3 ms | 40.9 % |
| Software | 1440p60 | 81.7 ms | 150.4 ms | 63.6 % |

Probe of a 1080p60 clip 10.3 ms; exact still at the end of a 120-frame GOP 46 ms; 12-picture filmstrip 95 ms; waveform of 20 s 10.7 ms. Sound starts 52 ms after play on WASAPI; paused playback does not wake up.

