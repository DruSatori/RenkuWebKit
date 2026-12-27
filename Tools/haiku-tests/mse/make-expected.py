#!/usr/bin/env python3
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
"""make-expected.py FIXTURES: writes FIXTURES/expected.json, the values mse-append.html checks a browser against.

They come from the fixtures alone: ffprobe lists the coded frames of every byte stream and the MSE spec's algorithms
(append window, coded frame removal, SourceBuffer.buffered, HTMLMediaElement.buffered, end of stream) are applied to
them here. No browser output is involved. Times are seconds.
"""
import json
import pathlib
import subprocess
import sys

REMOVE_START, REMOVE_END = 0.5, 1.0  # what the page passes to SourceBuffer.remove()
JOIN = 0.002  # frames this close are contiguous (WebM timecodes are rounded to 1 ms)

# Fixture name in mse-append.html -> the byte stream of each SourceBuffer (glob patterns, concatenated).
PRESENTATIONS = {
    "fMP4 H.264 + AAC (one file, one SourceBuffer)": [["avc-aac.mp4"]],
    "fMP4 DASH: H.264 and AAC in two SourceBuffers": [
        ["dash-mp4/init-0.m4s", "dash-mp4/seg-0-*.m4s"], ["dash-mp4/init-1.m4s", "dash-mp4/seg-1-*.m4s"]],
    "WebM VP9 + Opus (one file)": [["vp9-opus.webm"]],
    "WebM VP8 + Vorbis (one file)": [["vp8-vorbis.webm"]],
    "WebM live (unknown Segment size, no Cues)": [["vp9-opus-live.webm"]],
    "WebM DASH: VP9 and Opus in two SourceBuffers": [
        ["dash-webm/init-0.webm", "dash-webm/seg-0-*.webm"], ["dash-webm/init-1.webm", "dash-webm/seg-1-*.webm"]],
    "fMP4 AV1": [["av1.mp4"]],
    "eviction": [["avc.mp4"]],
}


def read_tracks(data):
    """The tracks of a byte stream: kind, size and frames (pts, end, dts, sync) in decode order."""
    probe = json.loads(subprocess.run(
        ["ffprobe", "-v", "error", "-show_streams", "-show_packets", "-of", "json", "-i", "pipe:0"],
        input=data, stdout=subprocess.PIPE, check=True).stdout)
    tracks = []
    for stream in probe["streams"]:
        packets = [p for p in probe["packets"] if p["stream_index"] == stream["index"]]
        frames, need_sync = [], True
        for i, p in enumerate(packets):
            pts = float(p["pts_time"])
            duration = float(p.get("duration_time", 0))
            if not duration:  # WebM blocks may have none: the distance to the neighbouring block
                a, b = (i, i + 1) if i + 1 < len(packets) else (i - 1, i)
                duration = float(packets[b]["dts_time"]) - float(packets[a]["dts_time"])
            sync = "K" in p["flags"]
            # Coded frame processing 1.8-1.11: frames before appendWindowStart (0) are dropped, then up to a sync frame.
            if pts < 0 or (need_sync and not sync):
                need_sync = True
                continue
            need_sync = False
            frames.append((pts, pts + duration, float(p["dts_time"]), sync))
        tracks.append({"kind": stream["codec_type"], "width": stream.get("width", 0), "height": stream.get("height", 0),
                       "frames": frames})
    return tracks


def ranges_of(frames):
    ranges = []
    for start, end, *_ in sorted(frames):
        if ranges and start <= ranges[-1][1] + JOIN:
            ranges[-1][1] = max(ranges[-1][1], end)
        else:
            ranges.append([start, end])
    return ranges


def intersect(a, b):
    return [[max(x[0], y[0]), min(x[1], y[1])] for x in a for y in b if max(x[0], y[0]) < min(x[1], y[1])]


def buffered(ranges_list, ended):
    """The buffered algorithm, same for SourceBuffer (over tracks) and HTMLMediaElement (over SourceBuffers)."""
    highest = max(r[-1][1] for r in ranges_list)
    result = [[0, highest]]
    for ranges in ranges_list:
        if ended:
            ranges = ranges[:-1] + [[ranges[-1][0], highest]]
        result = intersect(result, ranges)
    return result


def remove(frames):
    """Coded frame removal of [REMOVE_START, REMOVE_END): extended to the track's next sync frame at or after
    REMOVE_END, plus the frames that depend on a removed one (everything after it in decode order up to a sync)."""
    end = min((f[0] for f in frames if f[3] and f[0] >= REMOVE_END), default=float("inf"))
    kept, broken = [], False
    for f in frames:
        if f[3]:
            broken = False
        if REMOVE_START <= f[0] < end:
            broken = True
        if not broken:
            kept.append(f)
    return kept


def main():
    root = pathlib.Path(sys.argv[1])
    expected = {}
    for name, streams in PRESENTATIONS.items():
        buffers = []
        for patterns in streams:
            files = [f for pattern in patterns for f in sorted(root.glob(pattern))]
            if len(files) < len(patterns):
                sys.exit(f"missing fixtures for {name}: {patterns}")
            buffers.append(read_tracks(b"".join(f.read_bytes() for f in files)))
        full = [[ranges_of(t["frames"]) for t in b] for b in buffers]
        cut = [[ranges_of(remove(t["frames"])) for t in buffers[0]]] + full[1:]
        video = [t for b in buffers for t in b if t["kind"] == "video"]
        expected[name] = {
            "sourceBuffers": [buffered(b, False) for b in full],
            "element": buffered([buffered(b, False) for b in full], False),
            "afterRemove": buffered(cut[0], False),
            "endedElement": buffered([buffered(b, True) for b in cut], True),
            "endedDuration": max(r[-1][1] for b in cut for r in b),
            "width": video[0]["width"], "height": video[0]["height"],
            "videoTracks": len(video), "audioTracks": sum(t["kind"] == "audio" for b in buffers for t in b),
        }
    (root / "expected.json").write_text(json.dumps(expected, indent=1) + "\n")
    print(json.dumps(expected))


main()
