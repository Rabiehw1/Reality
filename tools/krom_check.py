#!/usr/bin/env python3
"""Run homebrew test programs that come with a reference picture (e.g. Peter Lemon's
N64 tests, not shipped with Reality) and report how close Reality's output is.

usage: krom_check.py <reality binary> <tests dir> [filter] [--frames N]
"""
import os, subprocess, sys, tempfile
from PIL import Image, ImageChops

def run(binary, rom, frames, out):
    env = dict(os.environ)
    subprocess.run([binary, "--headless", "--frames", str(frames), "--dump", out, "--dump-every", str(frames - 1),
                    "--config-dir", os.path.join(out, "cfg"), rom], env=env,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=600)
    pics = sorted(p for p in os.listdir(out) if p.endswith(".png"))
    return os.path.join(out, pics[-1]) if pics else None

def score(pic, ref):
    a = Image.open(pic).convert("RGB")
    b = Image.open(ref).convert("RGB")
    a = a.resize(b.size, Image.NEAREST)
    diff = ImageChops.difference(a, b).convert("L")
    bad = sum(1 for v in diff.getdata() if v > 24)
    return 1.0 - bad / (b.size[0] * b.size[1])

def main():
    binary, root = sys.argv[1], sys.argv[2]
    flt = sys.argv[3] if len(sys.argv) > 3 and not sys.argv[3].startswith("--") else ""
    frames = 120
    if "--frames" in sys.argv:
        frames = int(sys.argv[sys.argv.index("--frames") + 1])
    for dirpath, _, files in sorted(os.walk(root)):
        for f in sorted(files):
            if not f.upper().endswith(".N64") or flt.lower() not in os.path.join(dirpath, f).lower():
                continue
            ref = os.path.join(dirpath, os.path.splitext(f)[0] + ".png")
            if not os.path.exists(ref):
                continue
            with tempfile.TemporaryDirectory() as out:
                try:
                    pic = run(binary, os.path.join(dirpath, f), frames, out)
                except subprocess.TimeoutExpired:
                    pic = None
                s = score(pic, ref) if pic else 0.0
                rel = os.path.relpath(os.path.join(dirpath, f), root)
                print(f"{s*100:6.1f}%  {rel}", flush=True)

if __name__ == "__main__":
    main()
