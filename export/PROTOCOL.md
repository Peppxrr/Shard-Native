# shard-export protocol

`shard-export` runs one export and exits. The app starts it as a child
process, writes the job, reads JSON lines back and may cancel it. The C++
side of this protocol is `export/include/shard/export/protocol.h`
(`shard_export_protocol`); the UI uses `ExportClient` from there instead of
speaking it by hand.

Protocol version: **1** (`kProtocolVersion`). A job with another version is
refused.

## Command line

| Command | What it does |
| --- | --- |
| `shard-export` | Reads one job line from stdin, then watches stdin for a cancel line. Closing stdin cancels too. |
| `shard-export --job <file>` | Reads the job from a UTF-8 file. Stdin still takes a cancel line; its end does not cancel. |
| `shard-export --encoders` | Probes the encoders, prints one `encoders` line and exits 0. Takes up to a few seconds. |
| `shard-export --version` | Prints `shard-export <version> protocol <n>` and exits 0. |

The worker lowers its own priority before it starts: `BELOW_NORMAL` CPU
priority and `D3DKMTSetProcessSchedulingPriorityClass` `BELOW_NORMAL` on
Windows, nice 5 on Linux. It shows no window and no error dialogs.

### Exit codes

| Code | Meaning |
| --- | --- |
| 0 | The export finished (or `--encoders` / `--version` ran). |
| 1 | The export failed, or the job could not be read. |
| 2 | The export was cancelled. |

The last stdout line is a `done` message in every case except a crash. Treat
a missing `done` as a failure.

## Streams

- **stdin**: the job (one line), later an optional cancel line.
- **stdout**: JSON lines only, UTF-8, one object per line, `\n` ended.
  Invalid UTF-8 from file names or drivers is replaced with U+FFFD.
- **stderr**: free-form log lines (`[shard-export] ...`, `[media] ...`, FFmpeg
  warnings). For the log only; never parsed.

## Job (app to worker)

One line:

```json
{
  "type": "export",
  "protocol": 1,
  "id": "a1b2c3",
  "input": "D:/Clips/Game/clip.mp4",
  "outputDir": "D:/Clips/Game",
  "project": {
    "videoClips": [
      { "timelineStart": 0, "sourceStart": 3.5, "sourceEnd": 12.0 },
      { "timelineStart": 8.5, "sourceStart": 20.0, "sourceEnd": 31.25 }
    ],
    "audioTracks": [
      {
        "streamIndex": 1, "name": "Game", "included": true, "muted": false, "volume": 1.0,
        "clips": [{ "timelineStart": 0, "sourceStart": 3.5, "sourceEnd": 12.0 }]
      }
    ]
  },
  "settings": { "targetMb": 10, "encoder": "auto", "resolution": "source" },
  "method": "auto"
}
```

| Field | Notes |
| --- | --- |
| `id` | 1 to 64 characters from `A-Z a-z 0-9 - _`. Names the temporary file. |
| `input`, `outputDir` | UTF-8 paths. `outputDir` is created when missing. |
| `project.videoClips` | The timeline: source ranges in seconds, placed at `timelineStart`. Holes between clips export as black; the same shape as `TimelinePlan` in `shard/media/types.h` and the old app's export project. |
| `project.audioTracks` | One entry per source audio stream (`streamIndex` is the container stream index). `included: false` or `muted: true` leaves it out. `volume` is linear, 0 to 2. Holes export as silence. |
| `settings` | The `export` settings from `settings.json` (`shard/contract/settings.h`): `targetMb` (size limit), `encoder` (`auto` or an id from `--encoders`) and `resolution` (`source`, `1080p`, `720p`, `480p`, `360p`). Missing fields take the settings defaults. |
| `method` | `auto` for the app. Tests and benchmarks may force `copy`, `smart`, `gpu`, `hwdecode` or `software`; a forced method fails instead of falling back. |

## Cancel (app to worker)

```json
{"type":"cancel"}
```

The worker stops within about a second, deletes its temporary file, sends a
`done` with `cancelled: true` and exits 2. In stdin mode closing stdin does
the same, so a crashed app never leaves a worker behind.

## Messages (worker to app)

### progress

```json
{"type":"progress","phase":"Encoding","percent":42.5,"elapsedSec":12.7,"totalSec":29.75,"etaSec":3.1,"attempt":1}
```

| Field | Notes |
| --- | --- |
| `phase` | Text for the user: `Preparing export`, `Encoding`, `Encoding · retry 2`, `Correcting file size`, `Reducing resolution`, `Retrying with software decoding`, `Falling back to x264`. |
| `percent` | Of the current attempt. Never falls within one phase and attempt; starts again at 0 when either changes. |
| `elapsedSec`, `totalSec` | Timeline seconds done and in total. |
| `etaSec` | Seconds left in this attempt. Missing until there is a reasonable estimate. |
| `attempt` | 1 for the first file, higher while fitting the size limit (at most 6). |

Updates come at most every 100 ms while work moves, and the latest one is
repeated every second while it does not. An app that hears nothing for a long
time (`ExportClient`: 45 s) may consider the worker stuck and end it.

### done

Success:

```json
{"type":"done","ok":true,"path":"D:/Clips/Game/clip-edited.mp4","sizeMb":8.73,"overTarget":false,
 "method":"gpu","encoder":"h264_nvenc","width":1920,"height":1080,"attempts":1,"tookSec":6.2,"fallbacks":[]}
```

Failure or cancel:

```json
{"type":"done","ok":false,"cancelled":false,"error":"Could not fit the export under 10 MB after 6 attempts (smallest was 11.20 MB)","attempts":6,"tookSec":48.1,"fallbacks":[]}
```

| Field | Notes |
| --- | --- |
| `path` | The finished file: `<input stem>-edited.mp4` in `outputDir`, or `-edited-2.mp4`, `-edited-3.mp4`, ... when taken. Never overwrites a file. |
| `sizeMb` | MiB, two decimals. |
| `overTarget` | Always false today: a file over the limit is not published. Kept for the old contract. |
| `method` | How it was made: `copy` (packets copied), `smart` (copied with the pictures around each cut re-encoded), `gpu` (decoded and encoded on the GPU), `hwdecode` (GPU decoding, CPU scaling), `software`. |
| `encoder` | The video encoder id; empty for `copy`. |
| `fallbacks` | Faster ways that did not work, as `"<way>: <reason>"`, oldest first. For the log. |
| `error` | Text for the user. |

### encoders

Only from `--encoders`:

```json
{"type":"encoders","encoders":[
  {"id":"h264_nvenc","label":"NVIDIA NVENC H.264","codec":"h264","vendor":"nvidia","hardware":true,"preferred":true},
  {"id":"libx264","label":"x264 H.264 (CPU)","codec":"h264","vendor":"cpu","hardware":false,"preferred":false}]}
```

Hardware encoders are listed only when a one-frame test encode works on this
PC; CPU encoders are always listed. `preferred` marks what `auto` uses first.

## Files

The worker writes `<outputDir>/.shard-export-<id>.partial` and renames it to
the final name only when it is complete and under the limit (`MoveFileExW`
without replacing on Windows, `renameat2(RENAME_NOREPLACE)` or `link` on
Linux). The temporary name has no video extension, so the library never
picks it up. Failure and cancel delete it. If the worker is killed,
`ExportClient` deletes it.

## What the worker does

1. **Copy or smart render**, only when the size stays the same and the
   source already has the wanted codec (`auto` wants H.264; 10-bit H.264 is
   never kept). Pieces that start on a keyframe are copied as they are. For
   H.264, other cuts re-encode the pictures from the cut to the next
   keyframe with x264 (quality 17, no B-frames, its own parameter set ids)
   and copy the rest; HEVC and AV1 are only copied. The joints are checked
   by comparing small stills of the source and the result. Tried only when
   the estimate fits 97 % of the limit, and kept only when the file fits the
   limit; otherwise the worker goes on to encode.
2. **Encode**, trying in order until one works:
   - `gpu`: hardware decoding and scaling on the encoder's GPU, pictures
     handed to NVENC, AMF or Quick Sync without leaving the GPU (Windows).
   - `hwdecode`: hardware decoding, CPU scaling, any encoder.
   - `software`: CPU decoding.
   - then the next encoder (`auto`: the GPU's H.264 encoder, then x264).
3. **Size limit**, as the old app: the first attempt aims at quality with
   the bitrate as a cap; later attempts aim at 90 % of the limit minus
   192 kbit/s audio, scale the bitrate by `limit / size × 0.96`, and drop to
   720p / 480p / 360p when the size stops shrinking. At most 6 attempts. An
   attempt stops as soon as its file is over the limit.
4. **Audio**: the included tracks mixed to one stereo 48 kHz AAC track at
   192 kbit/s, titled "Audio Mix", through a limiter when more than one
   track is mixed.

The output is MP4 with `+faststart`, `hvc1` for HEVC, and the source's
metadata.
