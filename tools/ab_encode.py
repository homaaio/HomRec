#!/usr/bin/env python3
"""A/B test of the h264_nvenc arguments HomRec records with. No HomRec build needed, about 5 minutes.

    python tools/ab_encode.py --clip "D:\\videos\\gameplay.mp4"

The clip should be real gameplay, at least 10 s long, ideally 1080p60. Each variant encodes the same
frames at real-time speed (-re). Measured: NVENC utilisation (nvidia-smi), ffmpeg CPU time and peak memory
(-benchmark), file size, SSIM against the input frames. Results: logs/perf/ab-<time>/results.md
"""
import argparse
import csv
import datetime
import os
import re
import shutil
import statistics
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SETPARAMS = "setparams=range=tv:colorspace=smpte170m:color_primaries=smpte170m:color_trc=smpte170m"
UPLOAD = "format=nv12,hwupload," + SETPARAMS
AQ = ["-spatial_aq", "1", "-aq-strength", "8"]
# name, preset, tune, spatial AQ, upload before the fps filter
VARIANTS = [
    ("current_p4_hq_aq", "p4", "hq", True, False),
    ("p4_hq", "p4", "hq", False, False),
    ("p2_hq_aq", "p2", "hq", True, False),
    ("p1_hq_aq", "p1", "hq", True, False),
    ("p1_ll", "p1", "ll", False, False),
    ("current_upload_first", "p4", "hq", True, True),
]
STATIC_VARIANTS = ("current_p4_hq_aq", "current_upload_first")


def run(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                          encoding="utf-8", errors="replace")


def find_nvidia_adapter(ffmpeg):
    for i in range(4):
        r = run([ffmpeg, "-hide_banner", "-v", "verbose", "-init_hw_device", "d3d11va=d3d:%d" % i,
                 "-f", "lavfi", "-i", "nullsrc", "-frames:v", "1", "-f", "null", "-"])
        if "10de:" in r.stderr.lower():
            return i
    return None


def encoder_args(preset, tune, aq, cq, adapter, upload_first):
    chain = [UPLOAD, "fps=60"] if upload_first else ["fps=60", UPLOAD]
    return (["-c:v", "h264_nvenc", "-preset", preset, "-tune", tune, "-rc", "vbr", "-cq", str(cq), "-b:v", "0"]
            + (AQ if aq else []) + ["-bf", "0", "-surfaces", "2", "-g", "120",
                                    "-init_hw_device", "d3d11va=d3d:%d" % adapter, "-filter_hw_device", "d3d",
                                    "-vf", ",".join(chain)])


def sample_gpu(stop, rows):
    start = time.time()
    while not stop.wait(0.5):
        try:
            r = run(["nvidia-smi", "--query-gpu=utilization.encoder,clocks.video", "--format=csv,noheader,nounits"])
            enc, clock = [float(x) for x in r.stdout.splitlines()[0].split(",")]
        except (OSError, ValueError, IndexError):
            continue
        if time.time() - start > 2.0:  # skip the ramp-up
            rows.append((enc, clock))


def encode(ffmpeg, src, out, enc_args):
    cmd = ([ffmpeg, "-hide_banner", "-nostats", "-y", "-benchmark", "-threads", "1", "-filter_threads", "1",
            "-probesize", "32", "-analyzeduration", "1", "-re", "-f", "nut", "-i", src] + enc_args + [out])
    rows, stop = [], threading.Event()
    sampler = threading.Thread(target=sample_gpu, args=(stop, rows))
    sampler.start()
    try:
        r = run(cmd)
    finally:
        stop.set()
        sampler.join()
    if r.returncode != 0:
        return {"error": " | ".join(r.stderr.strip().splitlines()[-4:])}
    t = re.search(r"utime=([\d.]+)s stime=([\d.]+)s", r.stderr)
    m = re.search(r"maxrss=(\d+)\s*(?:KiB|kB)", r.stderr)
    frames = re.search(r"frame=\s*(\d+)", r.stderr)
    return {"enc_util": statistics.mean(x[0] for x in rows) if rows else None,
            "video_clock": statistics.mean(x[1] for x in rows) if rows else None,
            "cpu_s": float(t.group(1)) + float(t.group(2)) if t else None,
            "maxrss_mb": int(m.group(1)) / 1024 if m else None,
            "size_mb": os.path.getsize(out) / 1048576,
            "frames": int(frames.group(1)) if frames else None}


def ssim(ffmpeg, out, src):
    graph = ("[0:v]format=yuv420p,setpts=PTS-STARTPTS[a];[1:v]fps=60,format=yuv420p,setpts=PTS-STARTPTS[b];"
             "[a][b]ssim=shortest=1")
    r = run([ffmpeg, "-hide_banner", "-nostats", "-i", out, "-i", src, "-lavfi", graph, "-f", "null", "-"])
    m = re.search(r"All:([\d.]+)", r.stderr)
    return float(m.group(1)) if m else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--clip", required=True)
    ap.add_argument("--ffmpeg", default=os.path.join(ROOT, "ffmpeg", "ffmpeg.exe"))
    ap.add_argument("--seconds", type=int, default=10)
    ap.add_argument("--quality", type=int, default=70, help="HomRec's quality setting (0-100)")
    ap.add_argument("--repeats", type=int, default=2)
    a = ap.parse_args()
    ffmpeg = a.ffmpeg if os.path.isfile(a.ffmpeg) else shutil.which("ffmpeg")
    if not ffmpeg:
        sys.exit("ffmpeg not found, pass --ffmpeg")
    if not os.path.isfile(a.clip):
        sys.exit("clip not found: " + a.clip)
    adapter = find_nvidia_adapter(ffmpeg)
    if adapter is None:
        sys.exit("no NVIDIA D3D11 adapter found by ffmpeg")
    cq = 32 - int(max(0, min(100, a.quality)) / 100.0 * 15)  # same formula as src/core/tools.cpp

    out_dir = os.path.join(ROOT, "logs", "perf", "ab-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    os.makedirs(out_dir)
    sources = {}
    for name, pre in (("motion", "fps=60,"), ("static", "fps=2,")):
        sources[name] = os.path.join(out_dir, name + ".nut")
        r = run([ffmpeg, "-hide_banner", "-y", "-t", str(a.seconds), "-i", a.clip, "-an",
                 "-vf", pre + "scale=1920:1080,format=nv12", "-c:v", "rawvideo", "-f", "nut", sources[name]])
        if r.returncode != 0:
            sys.exit("could not prepare the input: " + r.stderr[-600:])

    jobs = [("motion", v) for v in VARIANTS] + [("static", v) for v in VARIANTS if v[0] in STATIC_VARIANTS]
    results = []
    for rep in range(a.repeats):
        for source, (name, preset, tune, aq, first) in (jobs if rep % 2 == 0 else jobs[::-1]):
            print("[%d/%d] %s %s" % (rep + 1, a.repeats, source, name), flush=True)
            out = os.path.join(out_dir, "%s-%s-%d.mkv" % (source, name, rep))
            res = encode(ffmpeg, sources[source], out, encoder_args(preset, tune, aq, cq, adapter, first))
            if "error" not in res:
                res["ssim"] = ssim(ffmpeg, out, sources[source]) if source == "motion" else None
                os.remove(out)
            else:
                print("  FAILED: " + res["error"])
            results.append(dict(res, source=source, variant=name, run=rep + 1))
    for p in sources.values():
        os.remove(p)

    keys = ["source", "variant", "run", "enc_util", "video_clock", "cpu_s", "maxrss_mb", "size_mb", "ssim",
            "frames", "error"]
    with open(os.path.join(out_dir, "results.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, keys)
        w.writeheader()
        w.writerows(results)

    cols = keys[3:10]
    lines = ["# NVENC A/B", "", "clip: %s, %d s, cq %d, adapter %d, median of %d runs" %
             (os.path.basename(a.clip), a.seconds, cq, adapter, a.repeats), "",
             "| source | variant | " + " | ".join(cols) + " |", "|" + "---|" * (len(cols) + 2)]
    for source, v in jobs:
        rs = [r for r in results if r["source"] == source and r["variant"] == v[0] and "error" not in r]
        cells = []
        for c in cols:
            vals = [r[c] for r in rs if r.get(c) is not None]
            cells.append(("%.5f" if c == "ssim" else "%.2f") % statistics.median(vals) if vals else "n/a")
        lines.append("| %s | %s | %s |" % (source, v[0], " | ".join(cells)))
    text = "\n".join(lines) + "\n"
    with open(os.path.join(out_dir, "results.md"), "w", encoding="utf-8") as f:
        f.write(text)
    print("\n" + text + "\nSaved in " + out_dir)


if __name__ == "__main__":
    main()
