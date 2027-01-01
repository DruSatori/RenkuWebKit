#!/usr/bin/env python3
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
"""Independent reader and writer of fragmented MP4 for DemuxerTest. Shares no code with the demuxer or FFmpeg.

mp4boxes.py samples FILE...    One line per coded frame of the concatenated FILEs, in decode order per track, from the
                               boxes alone: "track timescale decode_time presentation_time duration size". Durations are
                               the trun's, else the tfhd's, else the trex's. (Edit lists are not applied, so only the
                               durations and sizes are compared with the demuxer.)
mp4boxes.py variants AVC_AAC_MP4 OUTDIR
                               Rewrites the frames of a fragmented H.264 (with B-frames) + AAC file into the fragment
                               layouts run.sh tests, good-*.mp4, and malformed ones, bad-*.mp4.
"""
import pathlib
import struct
import sys


def boxes(data, start, end):
    while start < end:
        size, kind = struct.unpack_from(">I4s", data, start)
        header = 8
        if size == 1:
            size, header = struct.unpack_from(">Q", data, start + 8)[0], 16
        assert size >= header and start + size <= end, f"bad box {kind} at {start}"
        yield kind.decode("latin1"), start + header, start + size, start
        start += size


def find(data, start, end, *path):
    for kind, a, b, _ in boxes(data, start, end):
        if kind == path[0]:
            if len(path) == 1:
                yield a, b
            else:
                yield from find(data, a, b, *path[1:])


def u32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def read(data):
    """[(track, timescale, dts, cts offset, duration, flags, bytes)] in box order."""
    timescales, trex, samples = {}, {}, []
    for kind, a, b, start in boxes(data, 0, len(data)):
        if kind == "moov":
            for ta, tb in find(data, a, b, "trak"):
                (tkhd, _), = find(data, ta, tb, "tkhd")
                (mdhd, _), = find(data, ta, tb, "mdia", "mdhd")
                track = u32(data, tkhd + (20 if data[tkhd] else 12))
                timescales[track] = u32(data, mdhd + (20 if data[mdhd] else 12))
            for xa, _ in find(data, a, b, "mvex", "trex"):
                track, _, duration, size, flags = struct.unpack_from(">5I", data, xa + 4)
                trex[track] = (duration, size, flags)
        if kind != "moof":
            continue
        for ta, tb in find(data, a, b, "traf"):
            (h, _), = find(data, ta, tb, "tfhd")
            flags, track = u32(data, h) & 0xFFFFFF, u32(data, h + 4)
            assert flags & 0x20000 and not flags & 1, "only default-base-is-moof is supported here"
            defaults, o = list(trex[track]), h + 8 + (4 if flags & 2 else 0)
            for i, bit in enumerate((8, 0x10, 0x20)):
                if flags & bit:
                    defaults[i] = u32(data, o)
                    o += 4
            (d, _), = find(data, ta, tb, "tfdt")
            dts = struct.unpack_from(">Q", data, d + 4)[0] if data[d] else u32(data, d + 4)
            for r, _ in find(data, ta, tb, "trun"):
                flags, count, o = u32(data, r) & 0xFFFFFF, u32(data, r + 4), r + 8
                if flags & 1:
                    position = start + struct.unpack_from(">i", data, o)[0]
                    o += 4
                first = None
                if flags & 4:
                    first = u32(data, o)
                    o += 4
                for i in range(count):
                    value = [defaults[0], defaults[1], first if first is not None and not i else defaults[2], 0]
                    for k, bit in enumerate((0x100, 0x200, 0x400, 0x800)):
                        if flags & bit:
                            value[k] = u32(data, o)
                            o += 4
                    duration, size, sample_flags, cts = value
                    cts -= (cts & 0x80000000) * 2 if data[r] else 0
                    samples.append((track, timescales[track], dts, cts, duration, sample_flags, data[position:position + size]))
                    dts += duration
                    position += size
    return samples


def box(kind, *payload):
    payload = b"".join(payload)
    return struct.pack(">I4s", len(payload) + 8, kind.encode()) + payload


def full(kind, version, flags, *payload):
    return box(kind, struct.pack(">I", version << 24 | flags), *payload)


def with_trex(init, trex, tracks=None):
    """The initialization segment with its trex boxes replaced, {track: (duration, size, flags)}, and only the trak
    boxes of tracks (default: those with a trex)."""
    tracks = tracks or trex

    def keep(kind, a, b):
        if kind == "trak":
            (tkhd, _), = find(init, a, b, "tkhd")
            return u32(init, tkhd + (20 if init[tkhd] else 12)) in tracks
        return kind != "mvex"

    out = b""
    for kind, a, b, start in boxes(init, 0, len(init)):
        if kind == "moov":
            kept = b"".join(init[s:e] for k, p, e, s in boxes(init, a, b) if keep(k, p, e))
            out += box("moov", kept, box("mvex", *(full("trex", 0, 0, struct.pack(">5I", t, 1, *v)) for t, v in trex.items())))
        else:
            out += init[start:b]
    return out


def fragment(trafs, sequence=1, patch=None):
    """moof + mdat. trafs: [dict(track, runs=[[(dts, cts, duration, flags, bytes)...]...], fields, tfhd)].

    fields: which per-sample trun fields to write ("dscf": duration, size, cts, flags); tfhd: {"d"|"s"|"f": default}.
    The runs' data is laid out in trun order, trafs interleaved run by run. patch(name, bytes) may damage a box."""
    patch = patch or (lambda name, data: data)
    order = [(r, t) for r in range(max(len(t["runs"]) for t in trafs)) for t in range(len(trafs)) if r < len(trafs[t]["runs"])]

    def moof(positions):
        out = []
        for t, traf in enumerate(trafs):
            tfhd, defaults = traf.get("tfhd", {}), b""
            flags = 0x20000
            for key, bit in (("d", 8), ("s", 0x10), ("f", 0x20)):
                if key in tfhd:
                    flags |= bit
                    defaults += struct.pack(">I", tfhd[key])
            parts = [full("tfhd", 0, flags, struct.pack(">I", traf["track"]), defaults),
                     full("tfdt", 1, 0, struct.pack(">Q", traf["runs"][0][0][0]))]
            for r, run in enumerate(traf["runs"]):
                fields, entries = traf["fields"], b""
                for _, cts, duration, sample_flags, payload in run:
                    entries += b"".join(struct.pack(">I", v) for key, v in
                                        (("d", duration), ("s", len(payload)), ("f", sample_flags), ("c", cts & 0xFFFFFFFF)) if key in fields)
                bits = sum(bit for key, bit in (("d", 0x100), ("s", 0x200), ("f", 0x400), ("c", 0x800)) if key in fields)
                parts.append(patch(f"trun{t}.{r}", full("trun", 1, 1 | bits, struct.pack(">Ii", len(run), positions.get((r, t), 0)), entries)))
            out.append(patch(f"traf{t}", box("traf", *parts)))
        return patch("moof", box("moof", full("mfhd", 0, 0, struct.pack(">I", sequence)), *out))

    offset, positions = len(moof({})) + 8, {}
    for r, t in order:
        positions[r, t] = offset
        offset += sum(len(s[4]) for s in trafs[t]["runs"][r])
    return moof(positions) + box("mdat", *(s[4] for r, t in order for s in trafs[t]["runs"][r]))


def retime(samples, durations, start=0):
    """Gives samples new durations (cycled); decode times follow, composition offsets are kept."""
    out = []
    for i, (_, cts, _, flags, payload) in enumerate(samples):
        duration = durations[i % len(durations)]
        out.append((start, cts, duration, flags, payload))
        start += duration
    return out


def chunks(samples, n):
    return [samples[i:i + n] for i in range(0, len(samples), n)]


def variants(source, outdir):
    outdir = pathlib.Path(outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    data = pathlib.Path(source).read_bytes()
    init = data[:next(start for kind, _, _, start in boxes(data, 0, len(data)) if kind == "moof")]
    init = b"".join(init[s:e] for k, _, e, s in boxes(init, 0, len(init)) if k in ("ftyp", "moov"))
    tracks = {}
    for track, _, dts, cts, duration, flags, payload in read(data):
        tracks.setdefault(track, []).append((dts, cts, duration, flags, payload))
    video, audio = tracks[1], tracks[2]
    assert any(s[1] != video[0][1] for s in video), "the source has no B-frames"
    zero = {1: (0, 0, 0), 2: (0, 0, 0)}
    plain, video_only, audio_only = with_trex(init, zero), with_trex(init, {1: zero[1]}), with_trex(init, {2: zero[2]})

    def write(name, *parts):
        (outdir / name).write_bytes(b"".join(parts))

    def v(runs, fields="dscf", **more):
        return dict(track=1, runs=runs, fields=fields, **more)

    def a(runs, fields="ds", **more):
        return dict(track=2, runs=runs, fields=fields, **more)

    uneven_v, uneven_a = [512, 1024, 256, 768, 512, 1536, 300], [1024, 960, 2048, 480, 1024, 1100]
    vfr, afr = retime(video, uneven_v), retime(audio, uneven_a)

    # Durations vary inside each fragment; the last one of a fragment is neither the longest nor equal to the rest.
    write("good-vfr-video.mp4", video_only, *(fragment([v([c])]) for c in chunks(vfr, 12)))
    write("good-vfr-audio.mp4", audio_only, *(fragment([a([c])]) for c in chunks(afr, 10)))
    # Defaults only: a different tfhd default in every fragment, then only the trex default.
    parts, dts = [], 0
    for i, c in enumerate(chunks(audio, 10)):
        c = retime(c, [(1024, 960, 2048)[i % 3]], dts)
        dts = c[-1][0] + c[-1][2]
        parts.append(fragment([a([c], "s", tfhd={"d": c[0][2]})]))
    write("good-tfhd-default.mp4", audio_only, *parts)
    write("good-trex-default.mp4", with_trex(init, {1: (640, 0, 0), 2: (960, 0, 0)}),
          *(fragment([v([c], "scf"), a([d], "s")]) for c, d in zip(chunks(retime(video, [640]), 12), chunks(retime(audio, [960]), 20))))
    # Several truns per traf, several trafs per track, both tracks in one fragment with interleaved data, B-frames.
    write("good-multi-trun.mp4", plain, *(fragment([v(chunks(c, 5)), a(chunks(d, 7))]) for c, d in zip(chunks(vfr, 12), chunks(afr, 20))))
    write("good-multi-traf.mp4", plain, *(fragment([v([c[:5]]), a([d[:9]]), v([c[5:]]), a([d[9:]])])
                                   for c, d in zip(chunks(vfr[:48], 12), chunks(afr[:80], 20))))
    write("good-multi-track.mp4", plain, *(fragment([v([c]), a([d])]) for c, d in zip(chunks(vfr, 12), chunks(afr, 20))))
    # Zero durations: the last frame of each fragment, and one in the middle.
    zeroed = retime(audio, [1024, 1024, 0, 1024, 0])
    write("good-zero-duration.mp4", audio_only, *(fragment([a([c])]) for c in chunks(zeroed, 10)))

    # One frame of 48 MB, for ParserStateTest.
    write("big-unit.mp4", audio_only, fragment([a([[(0, 0, 1024, 0, bytes(48 << 20))]])]))

    first, second = chunks(vfr, 12)[:2]
    good = fragment([v([first])])

    def bad(name, patch=None, prefix=plain, trafs=None, tail=b""):
        write(name, prefix, good if prefix is plain and trafs is None else b"", fragment(trafs or [v([second])], 2, patch), tail)

    def patch_box(target, change):
        return lambda name, box_data: change(box_data) if name == target else box_data

    def set_u32(offset, value):
        return lambda b: b[:offset] + struct.pack(">I", value) + b[offset + 4:]

    # trun layout: size, type, version+flags, sample_count at 12, data_offset at 16, entries of 16 bytes from 20.
    bad("bad-trun-truncated.mp4", patch_box("trun0.0", lambda b: set_u32(0, len(b) - 24)(b[:-24])))
    bad("bad-trun-no-count.mp4", patch_box("trun0.0", lambda b: struct.pack(">I4sI", 12, b"trun", 0x000F01)))
    bad("bad-count-over-box.mp4", patch_box("trun0.0", set_u32(12, 13)))
    bad("bad-count-huge.mp4", patch_box("trun0.0", set_u32(12, 0xFFFFFFFF)))
    # No per-sample fields: nothing in the box bounds sample_count, only the data does.
    same = [(i * 1024, 0, 1024, 0, b"\0" * 100) for i in range(10)]
    defaults = {"d": 1024, "s": 100}
    bad("bad-count-huge-defaults.mp4", patch_box("trun0.0", set_u32(12, 0x0FFFFFFF)), trafs=[a([same], "", tfhd=defaults)])
    bad("bad-count-huge-size-zero.mp4", patch_box("trun0.0", set_u32(12, 0x0FFFFFFF)), trafs=[a([same], "", tfhd={"d": 1024, "s": 0})])
    bad("bad-trex-missing.mp4", prefix=with_trex(init, {1: (0, 0, 0)}, (1, 2)), trafs=[v([first]), a([afr[:9]])])
    bad("bad-traf-overruns-moof.mp4", patch_box("traf0", lambda b: set_u32(0, len(b) + 64)(b)))
    bad("bad-sample-outside-mdat.mp4", patch_box("trun0.0", set_u32(16, 0x7FFFFFF0)))
    bad("bad-sample-negative-offset.mp4", patch_box("trun0.0", set_u32(16, 0x80000000)))
    bad("bad-sample-size-over-mdat.mp4", patch_box("trun0.0", set_u32(24, 0xFFFFFFF0)))
    # A tfhd whose flags promise three default fields it does not have.
    tfhd = full("tfhd", 0, 0x20000, struct.pack(">I", 1))
    bad("bad-tfhd-truncated.mp4", patch_box("traf0", lambda b: b.replace(tfhd, full("tfhd", 0, 0x20038, struct.pack(">I", 1)))))


def main():
    if sys.argv[1] == "samples":
        data = b"".join(pathlib.Path(f).read_bytes() for f in sys.argv[2:])
        for track, timescale, dts, cts, duration, _, payload in read(data):
            print(track, timescale, dts, dts + cts, duration, len(payload))
    elif sys.argv[1] == "variants":
        variants(sys.argv[2], sys.argv[3])
    else:
        sys.exit(__doc__)


main()
