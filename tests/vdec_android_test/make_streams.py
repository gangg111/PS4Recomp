# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes the Annex-B test streams of vdec_android_test with the ffmpeg command-line tool
(libx264 and libx265 required).

Every frame is stamped with its index: a grey picture (Y 128) with STAMP_BITS blocks of
BLOCK x BLOCK luma samples in the top-left corner, block b at x = b * BLOCK, set to Y 235 when
bit b of the index is 1 and Y 16 when it is 0. U and V are flat per frame:
U = 64 + 16 * (i % 8), V = 192 - 16 * (i % 8). The test reads the index back from the decoded
picture, which gives the display order, and checks the chroma plane order.

Usage: python make_streams.py <out-dir>
Writes avc.h264 (two segments: 352x288 then 320x240, so the SPS changes mid-stream),
hevc.h265 and hevc10.h265 (Main10). Every access unit starts with an access unit delimiter.
Next to each stream, from FFmpeg (independent of the decoder under test):
  <stream>.order  the display index of every access unit, in decode order, one per line
                  (ffprobe's packet position of each displayed frame is the offset of its
                  access unit delimiter);
  <stream>.ref    the decoded pictures in display order: NV12, or P010 (16-bit little-endian
                  words) for Main10, each at its own size.
"""
import os
import subprocess
import sys

BLOCK = 32
STAMP_BITS = 8
FRAMES = 60


def raw_frames(width, height, count, ten_bit, first=0):
    out = bytearray()
    for i in range(first, first + count):
        y = bytearray([128]) * (width * height)
        for b in range(STAMP_BITS):
            v = 235 if (i >> b) & 1 else 16
            for row in range(BLOCK):
                start = row * width + b * BLOCK
                y[start:start + BLOCK] = bytes([v]) * BLOCK
        cw, ch = width // 2, height // 2
        u = bytes([64 + 16 * (i % 8)]) * (cw * ch)
        v = bytes([192 - 16 * (i % 8)]) * (cw * ch)
        plane = bytes(y) + u + v
        if ten_bit:  # 10-bit little-endian words, the same levels scaled by 4
            plane = b"".join((s << 2).to_bytes(2, "little") for s in plane)
        out += plane
    return bytes(out)


def encode(width, height, count, first, codec, ten_bit, path):
    pix = "yuv420p10le" if ten_bit else "yuv420p"
    cmd = ["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", pix, "-s", f"{width}x{height}",
           "-r", "30", "-i", "-"]
    if codec == "avc":
        cmd += ["-c:v", "libx264", "-preset", "medium", "-crf", "12", "-bf", "3", "-g", "24",
                "-x264-params", "aud=1:b-pyramid=normal:keyint_min=24:scenecut=0", "-f", "h264"]
    else:
        cmd += ["-c:v", "libx265", "-preset", "medium", "-crf", "12",
                "-x265-params", "aud=1:bframes=3:keyint=24:min-keyint=24:scenecut=0:open-gop=0:log-level=error",
                "-f", "hevc"]
    if ten_bit:
        cmd += ["-pix_fmt", pix]
    cmd.append(path)
    subprocess.run(cmd, input=raw_frames(width, height, count, ten_bit, first), check=True)


def reference(path, ten_bit):
    """Decodes a stream that keeps one picture size to raw pictures in display order."""
    pix = "p010le" if ten_bit else "nv12"
    return subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-f", "rawvideo", "-pix_fmt", pix, "-"],
                          check=True, stdout=subprocess.PIPE).stdout


def write_order(path):
    """Display index of every access unit, in decode order."""
    probe = subprocess.run(["ffprobe", "-v", "error", "-show_frames", "-show_entries", "frame=pkt_pos", "-of", "csv=p=0",
                            path], check=True, stdout=subprocess.PIPE, text=True).stdout
    positions = [int(line.split(",")[0]) for line in probe.splitlines() if line.strip()]
    by_pos = sorted(range(len(positions)), key=lambda i: positions[i])
    with open(path + ".order", "w") as f:
        for display in by_pos:
            f.write(f"{display}\n")


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    a = os.path.join(out, "avc_a.h264")
    b = os.path.join(out, "avc_b.h264")
    encode(352, 288, FRAMES, 0, "avc", False, a)
    encode(320, 240, FRAMES, FRAMES, "avc", False, b)
    avc = os.path.join(out, "avc.h264")
    with open(avc, "wb") as f, open(avc + ".ref", "wb") as r:
        for p in (a, b):
            with open(p, "rb") as s:
                f.write(s.read())
            r.write(reference(p, False))
            os.remove(p)
    write_order(avc)
    for name, ten_bit in (("hevc.h265", False), ("hevc10.h265", True)):
        path = os.path.join(out, name)
        encode(352, 288, FRAMES, 0, "hevc", ten_bit, path)
        with open(path + ".ref", "wb") as r:
            r.write(reference(path, ten_bit))
        write_order(path)


if __name__ == "__main__":
    main()
