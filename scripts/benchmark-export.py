"""Compares shard-export with the old Electron app's FFmpeg command lines.

    python scripts/benchmark-export.py [--runs 3] [--case trim|size|720p] [--json <file>]

Windows with an NVIDIA card: both ways use NVENC, as "auto" does there. Makes
its own minute of 1080p60 video in a temporary folder, deletes it afterwards
and touches nothing else. One round of every case takes about 100 s; the PC
should have nothing else to do. Prints medians; they go into
docs/BENCHMARKS.md.
"""
import argparse
import ctypes
import json
import os
import pathlib
import statistics
import subprocess
import tempfile
import time
from ctypes import wintypes as w

ROOT = pathlib.Path(__file__).resolve().parent.parent
MIB = 1048576


class Memory(ctypes.Structure):
    _fields_ = [("cb", w.DWORD), ("faults", w.DWORD)] + [
        (name, ctypes.c_size_t) for name in ("peakWs", "ws", "a", "b", "c", "d", "commit", "peakCommit")]


def cost(process):
    """CPU seconds and peak commit (MiB) of a process that has ended."""
    kernel = ctypes.WinDLL("kernel32")
    handle = w.HANDLE(int(process._handle))
    times = [w.FILETIME() for _ in range(4)]
    kernel.GetProcessTimes(handle, *[ctypes.byref(t) for t in times])
    memory = Memory(cb=ctypes.sizeof(Memory))
    kernel.K32GetProcessMemoryInfo(handle, ctypes.byref(memory), memory.cb)
    cpu = sum((t.dwHighDateTime << 32 | t.dwLowDateTime) / 1e7 for t in times[2:])
    return cpu, memory.peakCommit / MIB


def timed(command, text=None, folder=None):
    start = time.perf_counter()
    process = subprocess.Popen(command, cwd=folder, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    if text:
        process.stdin.write(text.encode())
        process.stdin.flush()
    output = process.stdout.read().decode(errors="replace")
    process.wait()
    return (time.perf_counter() - start, *cost(process), output, process.returncode)


def old_way(ffmpeg, folder, start, end, height, limit):
    """export.ts and export-video.ts of Electron 0.1.17: encode, measure, try again up to six times."""
    length, target = end - start, int(limit * MIB)
    rate = max(100, round(target * 8 * 0.9 / length / 1000 - 192))
    width, height = (height * 16 // 9, height) if height else (1920, 1080)
    seek = start - 1 if start > 2 else 0
    s, e = start - seek, end - seek
    graph = (
        f"[0:v:0]trim=start={s}:end={e},setpts=PTS-STARTPTS,scale={width}:{height},setsar=1[vp0];"
        "[vp0]concat=n=1:v=1:a=0[v];"
        f"[0:1]atrim=start={s}:end={e},asetpts=PTS-STARTPTS,aformat=sample_fmts=fltp:sample_rates=48000:"
        f"channel_layouts=stereo,apad=whole_dur={length}[a0_0];"
        "[a0_0]concat=n=1:v=0:a=1,volume=1[am0];[am0]anull[amix]")
    total = [0.0, 0.0, 0.0]
    for attempt in range(1, 7):
        limits = ["-maxrate", f"{rate}k", "-bufsize", f"{rate * 2}k"]
        quality = ["-cq", "23", "-b:v", "0"] if attempt == 1 else ["-b:v", f"{rate}k"]
        command = [ffmpeg, "-y", "-hwaccel", "d3d11va", *(["-ss", str(seek)] if seek else []), "-i", "src.mp4",
                   "-progress", "pipe:1", "-stats_period", "0.2", "-nostats", "-filter_complex", graph,
                   "-map", "[v]", "-map", "[amix]", "-c:v", "h264_nvenc", "-pix_fmt", "yuv420p", "-r", "60",
                   "-fps_mode", "cfr", "-preset", "p4", "-rc", "vbr", *quality, *limits,
                   "-c:a:0", "aac", "-b:a:0", "192k", "-movflags", "+faststart", "old.mp4"]
        wall, cpu, peak, _, code = timed(command, folder=folder)
        if code:
            raise SystemExit(f"ffmpeg ended with {code}")
        total = [total[0] + wall, total[1] + cpu, max(total[2], peak)]
        size = os.path.getsize(folder / "old.mp4")
        if size <= target:
            break
        if attempt > 1:
            rate = max(100, int(rate * target / size * 0.96))
    return total, size / MIB, f"{attempt} tries" + ("" if size <= target else ", over the limit: the export fails")


def new_way(worker, folder, start, end, height, limit, method):
    piece = [{"timelineStart": 0, "sourceStart": start, "sourceEnd": end}]
    job = {"type": "export", "protocol": 1, "id": "bench", "input": str(folder / "src.mp4"), "outputDir": str(folder / "out"),
           "project": {"videoClips": piece, "audioTracks": [
               {"streamIndex": 1, "name": "a", "included": True, "muted": False, "volume": 1, "clips": piece}]},
           "settings": {"targetMb": limit, "encoder": "auto", "resolution": f"{height}p" if height else "source"},
           "method": method}
    wall, cpu, peak, output, _ = timed([worker], json.dumps(job) + "\n")
    done = json.loads(output.strip().splitlines()[-1])
    if not done["ok"]:
        raise SystemExit(done["error"])
    size = os.path.getsize(done["path"])
    os.remove(done["path"])
    return [wall, cpu, peak], size / MIB, f"{done['method']}, {done['attempts']} tries"


def ffmpeg_program():
    """vendor/ffmpeg of this checkout, or of the one a worktree takes its dependencies from."""
    cache = ROOT / "build/windows-release/CMakeCache.txt"
    roots = [ROOT]
    if cache.exists():
        roots += [pathlib.Path(line.split("=", 1)[1]) for line in cache.read_text(encoding="utf-8").splitlines()
                  if line.startswith("SHARD_DEPS_ROOT")]
    found = [root / "vendor/ffmpeg/bin/ffmpeg.exe" for root in roots]
    return str(next((path for path in found if path.exists()), found[0]))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--case", choices=("trim", "size", "720p"))
    parser.add_argument("--json")
    parser.add_argument("--worker", default=str(ROOT / "build/windows-release/export/shard-export.exe"))
    parser.add_argument("--ffmpeg", default=ffmpeg_program())
    options = parser.parse_args()
    cases = {"trim": (1.3, 58.7, 0, 300), "size": (0, 60, 0, 10), "720p": (0, 60, 720, 300)}
    rows = []
    with tempfile.TemporaryDirectory(prefix="shard-export-bench-") as name:
        folder = pathlib.Path(name)
        (folder / "out").mkdir()
        subprocess.run(
            [options.ffmpeg, "-v", "error", "-f", "lavfi", "-i",
             "testsrc2=size=1920x1080:rate=60:duration=60,noise=alls=14:allf=t",
             "-f", "lavfi", "-i", "sine=frequency=440:duration=60", "-f", "lavfi", "-i", "sine=frequency=700:duration=60",
             "-map", "0", "-map", "1", "-map", "2", "-c:v", "h264_nvenc", "-preset", "p4", "-rc", "cbr", "-b:v", "16M",
             "-g", "120", "-bf", "2", "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "192k", str(folder / "src.mp4")],
            check=True)
        for case, work in cases.items():
            if options.case not in (None, case):
                continue
            ways = {"old": lambda: old_way(options.ffmpeg, folder, *work),
                    "new": lambda: new_way(options.worker, folder, *work, "auto")}
            if case == "trim":
                ways["new, forced GPU"] = lambda: new_way(options.worker, folder, *work, "gpu")
            for way, run in ways.items():
                results = [run() for _ in range(options.runs)]
                wall, cpu, peak = (statistics.median(r[0][i] for r in results) for i in range(3))
                rows.append({"case": case, "way": way, "wallSec": round(wall, 2), "cpuSec": round(cpu, 2),
                             "peakCommitMB": round(peak), "sizeMB": round(results[-1][1], 1), "how": results[-1][2]})
                print(f"{case:5} {way:16} {wall:6.2f} s  cpu {cpu:6.2f} s  peak {peak:4.0f} MB  "
                      f"{results[-1][1]:6.1f} MB  {results[-1][2]}", flush=True)
    if options.json:
        pathlib.Path(options.json).write_text(json.dumps(rows, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
