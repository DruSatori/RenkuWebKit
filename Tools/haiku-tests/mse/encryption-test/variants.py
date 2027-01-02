#!/usr/bin/env python3
# Copyright (c) 2027 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
"""Rewrites the encryption boxes of make-fixtures.sh's files for EncryptionTest. Shares no code with the demuxer.

variants.py FIXTURES OUTDIR    good-CLEAR-*.mp4 must have the frames of CLEAR-clear.mp4; bad-* must be refused. good-CLEAR-plain-* are
                               clear files with odd encryption boxes. nested-* nest one kind of box without end.

good-avc-mixed.mp4 is encrypted here, with the openssl command: in each fragment, clear frames and frames with two keys take
turns, so that the sample groups change within a fragment.
"""
import importlib.util
import pathlib
import struct
import subprocess
import sys

spec = importlib.util.spec_from_file_location("mp4boxes", pathlib.Path(__file__).parent.parent / "demuxer-test" / "mp4boxes.py")
sys.argv, arguments = ["mp4boxes.py", "samples"], sys.argv  # It runs main() when imported; this does nothing.
mp4 = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mp4)

# Bytes in front of the child boxes.
CONTAINERS = {"moov": 0, "trak": 0, "mdia": 0, "minf": 0, "stbl": 0, "moof": 0, "traf": 0, "mvex": 0, "sinf": 0, "schi": 0,
              "stsd": 8, "encv": 78, "avc1": 78, "enca": 28}
KEY_A = ("00112233445566778899aabbccddeeff", "0123456789abcdeffedcba9876543210")
KEY_B = ("b0b1b2b3b4b5b6b7b8b9babbbcbdbebf", "f0e1d2c3b4a5968778695a4b3c2d1e0f")


class Box:
    def __init__(self, kind, prefix=b"", children=None):
        self.kind, self.prefix, self.children = kind, prefix, children

    def bytes(self):
        payload = self.prefix + b"".join(c.bytes() for c in self.children or [])
        return struct.pack(">I4s", len(payload) + 8, self.kind.encode("latin1")) + payload

    def all(self, *kinds):
        for child in self.children or []:
            if child.kind in kinds:
                yield child
            yield from child.all(*kinds)

    def parent_of(self, kind):
        for child in self.children or []:
            if child.kind == kind:
                return self
            found = child.parent_of(kind)
            if found:
                return found
        return None


def parse(data, start=0, end=None):
    result = []
    for kind, a, b, _ in mp4.boxes(data, start, len(data) if end is None else end):
        fields = CONTAINERS.get(kind)
        if fields is None:
            result.append(Box(kind, data[a:b]))
        else:
            result.append(Box(kind, data[a:a + fields], parse(data, a + fields, b)))
    return result


def parse_file(path):
    return Box("file", b"", parse(pathlib.Path(path).read_bytes()))


def write_file(path, root, fix=True):
    """Writes the boxes. fix: the offsets in trun and saio follow the size of the moof, and where its senc (or the free box
    that was one) went."""
    out = b""
    for box in root.children:
        if box.kind == "moof" and fix:
            size = len(box.bytes())
            for run in box.all("trun"):
                old = struct.unpack_from(">i", run.prefix, 8)[0]
                run.prefix = run.prefix[:8] + struct.pack(">i", old + size - box.size_before) + run.prefix[12:]
            for offsets in box.all("saio"):
                at = box.bytes().find(box.information)
                if at < 0 or getattr(offsets, "keep", False):
                    continue
                flags = struct.unpack_from(">I", offsets.prefix)[0]
                position = 16 if flags & 1 else 8
                long = flags >> 24
                offsets.prefix = offsets.prefix[:position] + struct.pack(">Q" if long else ">I", at)
        out += box.bytes()
    pathlib.Path(path).write_bytes(out)


def remember(root):
    for box in root.children:
        if box.kind == "moof":
            box.size_before = len(box.bytes())
            senc = next(box.all("senc"), None)
            box.information = senc.prefix[8:] if senc else None
    return root


def full(kind, version, flags, payload=b""):
    return Box(kind, struct.pack(">I", version << 24 | flags) + payload)


def protection(key_id, protected=1, iv_size=8, constant=b"", pattern=0):
    return struct.pack("4B", 0, pattern, protected, iv_size) + bytes.fromhex(key_id) + constant


def sgpd(*entries, version=1, kind=b"seig"):
    return full("sgpd", version, 0, kind + struct.pack(">II", len(entries[0]), len(entries)) + b"".join(entries))


def sbgp(*runs, kind=b"seig"):
    return full("sbgp", 0, 0, kind + struct.pack(">I", len(runs)) + b"".join(struct.pack(">II", *r) for r in runs))


def pssh(data, key_ids=(), version=1):
    ids = struct.pack(">I", len(key_ids)) + b"".join(map(bytes.fromhex, key_ids)) if version else b""
    return full("pssh", version, 0, bytes.fromhex("1077efecc0b24d02ace33c1e52e2fb4b") + ids + struct.pack(">I", len(data)) + data)


def set_bytes(box, offset, value):
    box.prefix = box.prefix[:offset] + value + box.prefix[offset + len(value):]


def sample_count(traf):
    return struct.unpack_from(">I", next(traf.all("trun")).prefix, 4)[0]


def openssl(key, iv, data):
    return subprocess.run(["openssl", "enc", "-aes-128-ctr", "-K", key, "-iv", iv.hex() + "0" * 16], input=data, capture_output=True, check=True).stdout


def mixed(fixtures, path):
    """Clear frames, key A and key B in turns, 4 of each, with subsamples; runs of groups do not end with fragments."""
    clear = (fixtures / "avc-clear.mp4").read_bytes()
    template = parse_file(fixtures / "avc-cenc.mp4")
    init = b"".join(b.bytes() for b in template.children if b.kind in ("ftyp", "moov"))
    frames = mp4.read(clear)
    out, index = init, 0
    for part in mp4.chunks(frames, 25):
        run, senc, groups = [], b"", []
        for _, _, dts, cts, duration, flags, payload in part:
            group = index // 4 % 3
            groups.append({0: 0x10001, 1: 0, 2: 0x10002}[group])
            if group:
                iv = struct.pack(">Q", 0xFFFFFFFFFFFFFFF0 + index & 0xFFFFFFFFFFFFFFFF)
                # Parts whose sizes are not whole blocks, and a clear end.
                first = min(len(payload) // 3, 1001)
                parts = [(5, first), (3, len(payload) - first - 8 - 2), (2, 0)]
                stream, at = b"", 0
                for c, e in parts:
                    stream += payload[at + c:at + c + e]
                    at += c + e
                stream, done, at = openssl((KEY_A if group == 1 else KEY_B)[1], iv, stream), b"", 0
                for c, e in parts:
                    done += payload[at:at + c] + stream[:e]
                    stream, at = stream[e:], at + c + e
                payload = done
                senc += iv + struct.pack(">H", len(parts)) + b"".join(struct.pack(">HI", *p) for p in parts)
            else:
                senc += struct.pack(">H", 0)
            run.append((dts, cts, duration, flags, payload))
            index += 1
        runs = []
        for g in groups:
            if runs and runs[-1][1] == g:
                runs[-1][0] += 1
            else:
                runs.append([1, g])
        extra = [sgpd(protection("00" * 16, 0, 0), protection(KEY_B[0])), sbgp(*runs), full("senc", 0, 2, struct.pack(">I", len(run)) + senc)]
        fragment = Box("file", b"", parse(mp4.fragment([dict(track=1, runs=[run], fields="dscf")])))
        moof = fragment.children[0]
        moof.size_before, moof.information = len(moof.bytes()), None
        next(moof.all("traf")).children += extra
        size = len(moof.bytes())
        for trun in moof.all("trun"):
            trun.prefix = trun.prefix[:8] + struct.pack(">i", struct.unpack_from(">i", trun.prefix, 8)[0] + size - moof.size_before) + trun.prefix[12:]
        out += b"".join(b.bytes() for b in fragment.children)
    path.write_bytes(out)


def main():
    fixtures, out = pathlib.Path(arguments[1]), pathlib.Path(arguments[2])
    out.mkdir(parents=True, exist_ok=True)
    mixed(fixtures, out / "good-avc-mixed.mp4")

    def variant(name, change, source="avc-cenc.mp4", fix=True):
        root = remember(parse_file(fixtures / source))
        change(root)
        write_file(out / (name + ".mp4"), root, fix)

    def fragments(root):
        return [(moof, traf) for moof in root.children if moof.kind == "moof" for traf in moof.all("traf")]

    def remove(root, *kinds):
        for box in [root, *root.all(*CONTAINERS)]:
            box.children = [c for c in box.children if c.kind not in kinds]

    def rename(root, kind, new):
        for box in list(root.all(kind)):
            box.kind = new

    # Where the IVs are.
    variant("good-avc-no-senc", lambda r: rename(r, "senc", "skip"))
    variant("good-avc-only-senc", lambda r: remove(r, "saiz", "saio"))

    def long_offsets(r):
        rename(r, "senc", "skip")
        for b in r.all("saio"):
            b.prefix = struct.pack(">I4sII", 1 << 24 | 1, b"cenc", 0, 1) + bytes(8)
        for b in r.all("saiz"):
            b.prefix = struct.pack(">I4sI", 1, b"cenc", 0) + b.prefix[4:]
    variant("good-avc-long-offsets", long_offsets)

    def other_information(r):
        for _, traf in fragments(r):
            traf.children += [full("saiz", 0, 1, b"abcd" + bytes(4) + b"\x05" + struct.pack(">I", 1)), full("saio", 0, 1, b"abcd" + bytes(4) + struct.pack(">II", 1, 0))]
            traf.children[-1].keep = True
    variant("good-avc-other-saiz", other_information)

    # Boxes where nobody reads them: they change nothing, neither for the demuxer nor for libavformat.
    bogus_senc = full("senc", 0, 2, struct.pack(">I", 1) + b"\xff" * 30)
    bogus_tenc = full("tenc", 0, 0, protection("ff" * 16))

    def nested_in_free(r):
        for _, traf in fragments(r):
            traf.children.insert(1, Box("free", b"", [bogus_senc, sgpd(protection("ff" * 16)), sbgp((100, 0x10001))]))
            traf.children.append(Box("free", b"", [bogus_senc]))
        next(r.all("sinf")).children.insert(0, Box("free", b"", [Box("schi", b"", [bogus_tenc]), full("schm", 0, 0, b"cbcs" + bytes(4))]))
        next(r.all("encv")).children.insert(0, Box("free", b"", [Box("sinf", b"", [Box("schi", b"", [bogus_tenc])])]))
        next(r.all("moov")).children.append(Box("free", b"", [pssh(b"hidden")]))
    variant("good-avc-nested-in-free", nested_in_free)

    def senc_in_init(r):
        moov = next(r.all("moov"))
        next(moov.all("trak")).children += [bogus_senc, full("saiz", 0, 0, b"\x10" + struct.pack(">I", 9))]
        next(moov.all("stbl")).children += [bogus_senc]
        moov.children += [bogus_senc]
    variant("good-avc-senc-in-init", senc_in_init)

    # Sample groups.
    def groups(where, count=None, default=protection("ff" * 16)):
        def change(r):
            set_bytes(next(r.all("tenc")), 4, default)
            entry = protection(KEY_A[0])
            if where == "init":
                next(r.all("stbl")).children.append(sgpd(protection("ee" * 16), entry))
            for _, traf in fragments(r):
                n = sample_count(traf)
                if where == "fragment":
                    traf.children.append(sgpd(entry))
                traf.children.insert(1, sbgp((n if count is None else count(n), 2 if where == "init" else 0x10001)))
        return change
    variant("good-avc-group-in-fragment", groups("fragment"))
    variant("good-avc-group-in-init", groups("init"))
    variant("good-avc-group-over-clear", groups("fragment", default=protection("00" * 16, 0, 0)))
    variant("good-avc-other-groups", lambda r: [t.children.extend([sgpd(b"\0\0", kind=b"roll"), sbgp((1, 1), kind=b"roll")]) for _, t in fragments(r)])

    def old_group(r):
        groups("fragment")(r)
        for b in r.all("sgpd"):
            b.prefix = struct.pack(">I4sI", 0, b"seig", 1) + protection(KEY_A[0])
    variant("good-avc-group-version-0", old_group)

    # Three events per fragment: two boxes next to each other, one alone; the first fragment follows the one of the moov.
    def init_data(r):
        for moof, _ in fragments(r):
            moof.children.insert(1, pssh(b"", [KEY_A[0]]))
            moof.children.insert(2, pssh(b"data", version=0))
            moof.children.append(pssh(b"x" * 300))
    variant("good-avc-pssh", init_data)
    variant("good-aac-cbcs-senc", lambda r: None, "aac-cbcs.mp4")
    variant("good-aac-cbcs-no-senc", lambda r: remove(r, "senc", "saiz", "saio"), "aac-cbcs.mp4")

    # Refused.
    def twice(kind, container):
        def change(r):
            for box in list(r.all(container)):
                found = [c for c in box.children if c.kind == kind]
                box.children += found[:1]
        return change
    for kind, container in (("senc", "traf"), ("saiz", "traf"), ("saio", "traf"), ("tenc", "schi"), ("schm", "sinf"), ("frma", "sinf"), ("schi", "sinf"), ("sinf", "encv"), ("stsd", "stbl")):
        variant(f"bad-two-{kind}", twice(kind, container))

    def two_groups(kind):
        def change(r):
            groups("fragment")(r)
            twice(kind, "traf")(r)
        return change
    variant("bad-two-sgpd", two_groups("sgpd"))
    variant("bad-two-sbgp", two_groups("sbgp"))

    def two_init_groups(r):
        groups("init")(r)
        twice("sgpd", "stbl")(r)
    variant("bad-two-sgpd-in-init", two_init_groups)
    for kind in ("sinf", "tenc", "schm", "schi", "frma"):
        variant(f"bad-no-{kind}", lambda r, kind=kind: remove(r, kind))
    variant("bad-tenc-outside-sinf", lambda r: next(r.all("stbl")).children.append(full("tenc", 0, 0, protection(KEY_A[0]))))
    variant("bad-tenc-in-trak", lambda r: next(r.all("trak")).children.append(full("tenc", 0, 0, protection(KEY_A[0]))))
    variant("bad-no-information", lambda r: remove(r, "senc", "saiz", "saio"))
    variant("bad-saiz-alone", lambda r: remove(r, "senc", "saio"))
    variant("bad-saio-alone", lambda r: remove(r, "senc", "saiz"))
    variant("bad-frma-encv", lambda r: set_bytes(next(r.all("frma")), 0, b"encv"))
    variant("bad-frma-short", lambda r: setattr(next(r.all("frma")), "prefix", b"avc"))

    def tenc(*payload):
        return lambda r: setattr(next(r.all("tenc")), "prefix", struct.pack(">I", payload[0]) + payload[1])
    one = 1 << 24
    variant("bad-iv-size-7", tenc(0, protection(KEY_A[0], iv_size=7)))
    variant("bad-iv-size-255", tenc(0, protection(KEY_A[0], iv_size=255)))
    variant("bad-protected-2", tenc(0, protection(KEY_A[0], protected=2)))
    variant("bad-cenc-constant-iv", tenc(0, protection(KEY_A[0], iv_size=0, constant=b"\x08" + bytes(8))))
    variant("bad-cenc-pattern", tenc(one, protection(KEY_A[0], pattern=0x19)))
    variant("bad-pattern-0-9", tenc(one, protection(KEY_A[0], pattern=0x09)))
    variant("bad-tenc-truncated", tenc(0, protection(KEY_A[0])[:-1]))
    variant("bad-constant-iv-empty", tenc(one, protection(KEY_A[0], iv_size=0, constant=b"\0", pattern=0x19)), "avc-cbcs.mp4")
    variant("bad-constant-iv-32", tenc(one, protection(KEY_A[0], iv_size=0, constant=b"\x20" + bytes(32), pattern=0x19)), "avc-cbcs.mp4")
    variant("bad-constant-iv-truncated", tenc(one, protection(KEY_A[0], iv_size=0, constant=b"\x10" + bytes(15), pattern=0x19)), "avc-cbcs.mp4")

    def senc(change):
        def apply(r):
            remove(r, "saiz", "saio")
            for b in r.all("senc"):
                b.prefix = change(b.prefix)
        return apply

    def patched(offset, form, value):
        return lambda p: p[:offset] + struct.pack(form, value) + p[offset + struct.calcsize(form):]
    variant("bad-senc-count-less", senc(patched(4, ">I", 1)))
    variant("bad-senc-count-huge", senc(patched(4, ">I", 0xFFFFFFFF)))
    variant("bad-senc-truncated", senc(lambda p: p[:-3]))
    variant("bad-senc-empty", senc(lambda p: p[:4]))
    variant("bad-senc-override", senc(patched(0, ">I", 3)))
    variant("bad-subsample-count-huge", senc(patched(16, ">H", 0xFFFF)))
    variant("bad-subsample-one-less", senc(lambda p: patched(20, ">I", struct.unpack_from(">I", p, 20)[0] - 1)(p)))
    variant("bad-subsample-one-more", senc(lambda p: patched(18, ">H", struct.unpack_from(">H", p, 18)[0] + 1)(p)))
    variant("bad-subsample-huge", senc(patched(20, ">I", 0xFFFFFFFF)))

    def offsets(change):
        def apply(r):
            rename(r, "senc", "skip")
            for b in r.all("saio"):
                b.keep = True
                change(b)
        return apply
    variant("bad-saio-outside", offsets(lambda b: set_bytes(b, 8, b"\x7f\xff\xff\xff")))
    variant("bad-saio-64-bit-overflow", offsets(lambda b: setattr(b, "prefix", struct.pack(">II", one, 1) + b"\xff" * 8)))
    variant("bad-saio-two-offsets", offsets(lambda b: setattr(b, "prefix", struct.pack(">IIII", 0, 2, 100, 200))))
    variant("bad-saio-no-offset", offsets(lambda b: setattr(b, "prefix", struct.pack(">II", 0, 0))))
    variant("bad-saio-count-huge", offsets(lambda b: setattr(b, "prefix", struct.pack(">II", 0, 0xFFFFFFFF))))

    def information_sizes(change):
        def apply(r):
            rename(r, "senc", "skip")
            for b in r.all("saiz"):
                change(b)
        return apply
    variant("bad-saiz-count-more", information_sizes(lambda b: set_bytes(b, 5, b"\xff\xff\xff\xff")))
    variant("bad-saiz-count-less", information_sizes(lambda b: set_bytes(b, 5, b"\0\0\0\x01")))
    variant("bad-saiz-too-small", information_sizes(lambda b: setattr(b, "prefix", struct.pack(">IBI", 0, 9, struct.unpack_from(">I", b.prefix, 5)[0]))))
    variant("bad-saiz-too-large", information_sizes(lambda b: setattr(b, "prefix", struct.pack(">IBI", 0, 255, struct.unpack_from(">I", b.prefix, 5)[0]))))

    def group_run(index, count=3):
        def change(r):
            groups("fragment")(r)
            for b in r.all("sbgp"):
                b.prefix = sbgp((count, index)).prefix
        return change
    variant("bad-group-index", group_run(0x10002))
    variant("bad-group-index-init", group_run(1))
    variant("bad-group-index-huge", group_run(0xFFFFFFFF))

    def group_box(prefix):
        def change(r):
            groups("fragment")(r)
            for b in r.all("sgpd"):
                b.prefix = prefix(b.prefix)
        return change
    variant("bad-sgpd-truncated", group_box(lambda p: p[:-1]))
    variant("bad-sgpd-count-huge", group_box(patched(12, ">I", 0xFFFFFFFF)))
    variant("bad-sgpd-length-short", group_box(patched(8, ">I", 19)))
    variant("bad-sgpd-version-2", group_box(patched(0, ">I", 2 << 24)))
    variant("bad-sgpd-iv-size", group_box(lambda p: p[:19] + b"\x05" + p[20:]))
    variant("bad-sbgp-truncated", lambda r: (groups("fragment")(r), [setattr(b, "prefix", b.prefix[:10]) for b in r.all("sbgp")]))
    variant("bad-compact-groups", lambda r: [t.children.append(full("csgp", 0, 0, b"seig" + bytes(12))) for _, t in fragments(r)])

    def sample_entry(index):
        def change(r):
            for b in r.all("trex", "tfhd"):
                if b.kind == "trex" or struct.unpack_from(">I", b.prefix)[0] & 2:
                    set_bytes(b, 8, struct.pack(">I", index))
        return change
    variant("bad-sample-entry", sample_entry(5))
    variant("bad-sample-entry-0", sample_entry(0))

    # Clear files play whatever encryption boxes they have. There is no event for a malformed "pssh" box.
    odd_pssh = {"long": pssh(b"1234").prefix + b"5", "short": pssh(b"1234").prefix[:-1], "empty": b"", "version-7": pssh(b"", version=7).prefix,
                "count-huge": patched(20, ">I", 0xFFFFFFFF)(pssh(b"", [KEY_A[0]]).prefix)}
    for name, payload in odd_pssh.items():
        for source, kind in (("avc-clear.mp4", "plain-"), ("avc-cenc.mp4", "")):
            variant(f"good-avc-{kind}pssh-{name}", lambda r: (next(r.all("moov")).children.append(Box("pssh", payload)), [m.children.append(Box("pssh", payload)) for m, _ in fragments(r)]), source)

    def plain_odd_boxes(r):
        next(r.all("stbl")).children += [sgpd(protection(KEY_A[0])), sgpd(protection(KEY_A[0]), version=9), full("senc", 0, 0, b"1")]
        next(r.all("avc1")).children += [Box("sinf", b"", [Box("frma", b"avc1")]), Box("sinf", b"short")]
        for _, t in fragments(r):
            t.children += [bogus_senc, bogus_senc, full("saiz", 0, 0, b"1"), sgpd(protection(KEY_A[0]), version=9), sbgp((9, 9)), sbgp((9, 9)), full("csgp", 0, 0, b"seig" + bytes(12))]
    variant("good-avc-plain-odd-boxes", plain_odd_boxes, "avc-clear.mp4")
    variant("bad-enca-version-1", lambda r: set_bytes(next(r.all("enca")), 8, b"\0\x01"), "aac-cenc.mp4")

    # The entry is there, but not counted: what is encrypted may not pass for clear.
    data = bytearray((fixtures / "avc-cenc.mp4").read_bytes())
    at = data.find(b"stsd")
    data[at + 8:at + 12] = struct.pack(">I", 0)
    (out / "bad-stsd-count-0.mp4").write_bytes(data)

    # WebM: changes of the same length.
    webm = (fixtures / "vp9-cenc.webm").read_bytes()

    def webm_variant(name, old, new):
        old, new = bytes.fromhex(old), bytes.fromhex(new)
        assert len(old) == len(new) and webm.count(old) == 1, (name, webm.count(old))
        (out / name).write_bytes(webm.replace(old, new))
    webm_variant("bad-algorithm.webm", "47e18105", "47e18103")
    webm_variant("bad-cipher-mode.webm", "47e88101", "47e88102")
    webm_variant("bad-encoding-type.webm", "50338101", "50338102")
    webm_variant("bad-no-key-id.webm", "47e290", "42e290")

    nested(fixtures, out)


def nested(fixtures, out):
    """Files in which one kind of box holds itself again and again, in every place where a parser could follow."""
    depth = 200000

    def nest(kind, count=depth, inner=b""):
        return b"".join(struct.pack(">I4s", len(inner) + 8 * (count - i), kind[i % len(kind)]) for i in range(count)) + inner

    def boxes(path, kind, change, source="avc-clear.mp4"):
        root = remember(parse_file(fixtures / source))
        change(root, Box("raw", nest(kind)))
        write_file(out / path, root)
    # A box of the kind "raw" is written without a header of its own.
    original = Box.bytes
    Box.bytes = lambda self: self.prefix if self.kind == "raw" else original(self)
    for kind in ("trak", "mdia", "minf", "stbl", "stsd", "sgpd", "sinf", "schi", "moov", "moof", "traf", "udta", "free", "mvex"):
        name = kind.encode()
        boxes(f"nested-{kind}-in-moov.mp4", [name], lambda r, b: next(r.all("moov")).children.append(b))
        boxes(f"nested-{kind}-in-trak.mp4", [name], lambda r, b: next(r.all("trak")).children.insert(1, b))
        boxes(f"nested-{kind}-in-stbl.mp4", [name], lambda r, b: next(r.all("stbl")).children.append(b))
        boxes(f"nested-{kind}-in-traf.mp4", [name], lambda r, b: next(r.all("traf")).children.append(b))
    boxes("nested-mixed-in-trak.mp4", [b"mdia", b"minf", b"stbl"], lambda r, b: next(r.all("trak")).children.append(b))
    for kind in (b"sinf", b"schi", b"encv", b"free"):
        for place in ("encv", "sinf", "schi"):
            boxes(f"nested-{kind.decode()}-in-{place}.mp4", [kind], lambda r, b: next(r.all(place)).children.append(b), "avc-cenc.mp4")
    Box.bytes = original

    def element(identifier, body):
        return identifier + struct.pack(">Q", len(body) | 1 << 56) + body

    def nest_elements(identifier):
        header = len(identifier) + 8
        return b"".join(identifier + struct.pack(">Q", header * (depth - 1 - i) | 1 << 56) for i in range(depth))
    tracks, entry, encodings, encoding, encryption, settings = (bytes.fromhex(x) for x in ("1654ae6b", "ae", "6d80", "6240", "5035", "47e7"))
    webm = (fixtures / "vp9-clear.webm").read_bytes()
    start = webm[:webm.index(bytes.fromhex("18538067"))] + bytes.fromhex("1853806701ffffffffffffff")
    path = [entry, encodings, encoding, encryption, settings]
    for name, identifier in (("tracks", tracks), ("entry", entry), ("encodings", encodings), ("encoding", encoding), ("encryption", encryption), ("settings", settings), ("video", b"\xe0"), ("void", b"\xec")):
        for level in range(len(path) + 1):
            body = nest_elements(identifier)
            for outer in reversed(path[:level]):
                body = element(outer, (bytes.fromhex("50338101") if outer == encoding else b"\xd7\x81\x01" if outer == entry else b"") + body)
            (out / f"nested-{name}-level-{level}.webm").write_bytes(start + element(tracks, body))
    for name, identifier in (("group", b"\xa0"), ("additions", bytes.fromhex("75a1")), ("cluster", bytes.fromhex("1f43b675"))):
        cluster = element(bytes.fromhex("1f43b675"), b"\xe7\x81\x00" + element(b"\xa0", nest_elements(identifier)))
        (out / f"nested-{name}-in-cluster.webm").write_bytes(webm + cluster)


main()
