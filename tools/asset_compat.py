"""Opt-in inspection and export tools for Unity assets on Windows."""

import argparse
from collections import defaultdict
from dataclasses import asdict, dataclass
import json
from pathlib import Path, PurePosixPath
import re
import struct
import wave


def relative_name(value):
    value = value.replace("\\", "/")
    path = PurePosixPath(value)
    if not path.parts or path.is_absolute() or ".." in path.parts or ":" in value or "\0" in value:
        raise ValueError(f"Invalid asset reference {value!r}")
    return path.as_posix().casefold()


class AssetIndex:
    def __init__(self, root):
        self.root = Path(root).resolve()
        self.paths = defaultdict(list)
        self.names = defaultdict(list)
        for path in sorted(self.root.rglob("*")):
            if path.is_file() and path.resolve().is_relative_to(self.root):
                key = relative_name(path.relative_to(self.root).as_posix())
                self.paths[key].append(path)
                self.names[PurePosixPath(key).name].append(path)

    def resolve(self, source, reference):
        if reference.lower().startswith("archive:/"):
            key = relative_name(reference[len("archive:/"):])
            candidates = self.paths.get(key, ())  # explicit extracted archive member
        else:
            key = relative_name(reference)
            local = relative_name((source.relative_to(self.root).parent / key).as_posix())
            candidates = self.paths.get(local) or self.paths.get(key)
            if not candidates and "/" not in key:
                candidates = self.names.get(key, ())
        if len(candidates) != 1:
            raise ValueError(f"{'Ambiguous' if candidates else 'Missing'} asset reference {reference!r}")
        return candidates[0]


def references(node):
    if isinstance(node, dict):
        if {"m_FileID", "m_PathID"} <= node.keys():
            yield "object", (node["m_FileID"], node["m_PathID"])
        if {"offset", "size", "path"} <= node.keys() and isinstance(node["path"], str) and node["path"]:
            yield "resource", (node["path"], node["offset"], node["size"])
        if {"m_Offset", "m_Size", "m_Source"} <= node.keys() and isinstance(node["m_Source"], str) and node["m_Source"]:
            yield "resource", (node["m_Source"], node["m_Offset"], node["m_Size"])
        for value in node.values():
            yield from references(value)
    elif isinstance(node, (list, tuple)):
        for value in node:
            yield from references(value)


def resource_range(index, source, name, offset, length):
    target = index.resolve(source, name)
    if not isinstance(offset, int) or not isinstance(length, int) or min(offset, length) < 0:
        raise ValueError(f"Invalid resource range in {name!r}")
    if offset + length > target.stat().st_size:
        raise ValueError(f"Resource range outside {name!r}")
    return target


def audit_serialized(root, inputs):
    import UnityPy
    from UnityPy.exceptions import TypeTreeError
    from UnityPy.files.SerializedFile import SerializedFile
    from unity_data import serialized_header

    index = AssetIndex(root)
    loaded = {}

    def read(path):
        if path not in loaded:
            with path.open("rb") as stream:
                if serialized_header(stream.read(48), path.stat().st_size) is None:
                    raise ValueError(f"Invalid SerializedFile header: {path}")
            env = UnityPy.load(str(path))
            files = list(env.files.values())
            if len(files) != 1 or not isinstance(files[0], SerializedFile):
                raise ValueError("Expected a loose SerializedFile")
            loaded[path] = files[0]
        return loaded[path]

    results = []
    for filename in inputs:
        path = index.resolve(index.root / "_", filename)
        asset = read(path)
        issues, opaque = [], []
        externals = []
        checked = {"object": 0, "resource": 0}
        for external in asset.externals:
            try:
                externals.append(index.resolve(path, external.path))
            except ValueError as exc:
                externals.append(None)
                issues.append(str(exc))
        for obj in asset.objects.values():
            try:
                tree = obj.read_typetree()
            except (ValueError, KeyError, AttributeError, TypeError, TypeTreeError, EOFError, IndexError,
                    NotImplementedError, struct.error) as exc:
                opaque.append({"id": obj.path_id, "type": obj.type.name, "error": str(exc)})
                continue
            for kind, value in references(tree):
                try:
                    if kind == "object":
                        file_id, object_id = value
                        if object_id == 0:
                            continue
                        if not isinstance(file_id, int) or not 0 <= file_id <= len(externals):
                            raise ValueError(f"Invalid file ID {file_id}")
                        target = path if file_id == 0 else externals[file_id - 1]
                        if target is None or object_id not in read(target).objects:
                            raise ValueError(f"Missing object {file_id}:{object_id}")
                    else:
                        name, offset, length = value
                        resource_range(index, path, name, offset, length)
                    checked[kind] += 1
                except (ValueError, OSError) as exc:
                    issues.append(f"Object {obj.path_id}: {exc}")
        results.append(dict(file=filename, format=asset.header.version, editor=asset.unity_version,
                            objects=len(asset.objects), external_files=len(externals),
                            checked=checked, opaque=opaque, issues=issues))
    return results


ASTC_BLOCKS = {(4, 4), (5, 4), (5, 5), (6, 5), (6, 6), (8, 5), (8, 6), (8, 8),
               (10, 5), (10, 6), (10, 8), (10, 10), (12, 10), (12, 12)}


def astc_image(data):
    """Decode a 2D LDR surface to 8-bit RGBA for a desktop image import."""
    from PIL import Image
    import texture2ddecoder

    if len(data) < 16 or data[:4] != b"\x13\xab\xa1\x5c":
        raise ValueError("Invalid ASTC header")
    bx, by, bz = data[4:7]
    w, h, depth = (int.from_bytes(data[p:p+3], "little") for p in (7, 10, 13))
    if (bx, by) not in ASTC_BLOCKS or bz != 1 or depth != 1 or not w or not h:
        raise ValueError("Unsupported ASTC surface")
    blocks = ((w + bx - 1) // bx) * ((h + by - 1) // by)
    if len(data) != 16 + blocks * 16 or w * h > 8192 * 8192:
        raise ValueError("Invalid ASTC payload size or dimensions")
    pixels = texture2ddecoder.decode_astc(data[16:], w, h, bx, by)
    return Image.frombytes("RGBA", (w, h), pixels, "raw", "BGRA")


def export_astc(source, output, alpha=None, channel="R"):
    if output.resolve() in {path.resolve() for path in (source, alpha) if path is not None}:
        raise ValueError("ASTC export would overwrite an input")
    image = astc_image(source.read_bytes())
    if alpha is not None:
        mask = astc_image(alpha.read_bytes())
        if mask.size != image.size:
            raise ValueError("ASTC alpha dimensions differ")
        image.putalpha(mask.getchannel(channel))
    image.save(output, format="PNG")


@dataclass(frozen=True)
class Sample:
    rate: int
    channels: int
    frames: int
    offset: int
    size: int
    extra: tuple[int, ...]
    vorbis_setup: int | None


def fsb5(data):
    if len(data) < 60 or data[:4] != b"FSB5":
        raise ValueError("Invalid FSB5 header")
    version, count, headers, names, payload, codec = struct.unpack_from("<6I", data, 4)
    if version not in (0, 1):
        raise ValueError("Unsupported FSB5 version")
    base = 60 if version == 1 else 64
    header_end = base + headers
    data_start = header_end + names
    if not 0 < count <= headers // 8 or data_start + payload != len(data):
        raise ValueError("Invalid FSB5 table lengths")
    if names:
        if names < count * 4:
            raise ValueError("Truncated FSB5 name table")
        for i in range(count):
            name = struct.unpack_from("<I", data, header_end + i * 4)[0]
            if not count * 4 <= name < names or data.find(b"\0", header_end + name, data_start) < 0:
                raise ValueError("Invalid FSB5 sample name")
    pos = base
    entries = []
    rates = (4000, 8000, 11000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 96000)
    for _ in range(count):
        if pos + 8 > header_end:
            raise ValueError("Truncated FSB5 sample header")
        mode, = struct.unpack_from("<Q", data, pos)
        pos += 8
        rate_id = (mode >> 1) & 15
        if rate_id >= len(rates):
            raise ValueError("Unknown FSB5 sample rate index")
        rate = rates[rate_id]
        channels = (1, 2, 6, 8)[(mode >> 5) & 3]
        offset = ((mode >> 7) & 0x7ffffff) * 32
        frames = mode >> 34
        extras = []
        vorbis_setup = None
        more = mode & 1
        while more:
            if pos + 4 > header_end:
                raise ValueError("Truncated FSB5 extra header")
            flag, = struct.unpack_from("<I", data, pos)
            pos += 4
            more, length, kind = flag & 1, (flag >> 1) & 0xffffff, flag >> 25
            if pos + length > header_end:
                raise ValueError("FSB5 extra header exceeds table")
            extras.append(kind)
            if kind == 1 and length == 1:
                channels = data[pos]
            elif kind == 2 and length == 4:
                rate, = struct.unpack_from("<I", data, pos)
            elif codec == 15 and kind == 0x0b:
                if length < 4:
                    raise ValueError("Truncated FSB5 Vorbis setup identifier")
                vorbis_setup, = struct.unpack_from("<I", data, pos)
            pos += length
        if not rate or not channels or offset >= payload or (entries and offset <= entries[-1][0]):
            raise ValueError("Invalid FSB5 sample descriptor")
        entries.append((offset, rate, channels, frames, tuple(extras), vorbis_setup))
    if any(memoryview(data)[pos:header_end]):
        raise ValueError("Nonzero padding in FSB5 sample table")
    ends = [entry[0] for entry in entries[1:]] + [payload]
    samples = [Sample(rate, channels, frames, data_start + offset, end - offset, extra, setup)
               for (offset, rate, channels, frames, extra, setup), end in zip(entries, ends)]
    return codec, version == 1 and bool(data[0x20] & 1), samples


def export_pcm16(data, output, index):
    codec, big_endian, samples = fsb5(data)
    if codec != 2:
        raise ValueError(f"Unsupported FSB5 decode codec {codec}")
    if not 0 <= index < len(samples):
        raise ValueError("FSB5 sample index outside bank")
    sample = samples[index]
    size = sample.frames * sample.channels * 2
    if size > sample.size or set(sample.extra) - {1, 2}:
        raise ValueError("FSB5 PCM sample has unsupported metadata or a truncated payload")
    pcm = data[sample.offset:sample.offset + size]
    if big_endian:
        swapped = bytearray(pcm)
        swapped[::2], swapped[1::2] = pcm[1::2], pcm[::2]
        pcm = swapped
    with wave.open(str(output), "wb") as wav:
        wav.setparams((sample.channels, 2, sample.rate, sample.frames, "NONE", ""))
        wav.writeframes(pcm)


def shader_payload(data):
    if data[:4] == b"DXBC":
        if len(data) < 32:
            raise ValueError("Truncated Direct3D shader header")
        length, count = struct.unpack_from("<II", data, 24)
        if length != len(data) or count > (length - 32) // 4:
            raise ValueError("Invalid Direct3D shader container")
        tags = set()
        for i in range(count):
            offset, = struct.unpack_from("<I", data, 32 + i * 4)
            if not 32 + count * 4 <= offset <= length - 8:
                raise ValueError("Invalid Direct3D shader chunk location")
            size, = struct.unpack_from("<I", data, offset + 4)
            if size > length - offset - 8:
                raise ValueError("Invalid Direct3D shader chunk length")
            tags.add(data[offset:offset+4])
        if b"DXIL" in tags:
            return "DXIL"
        if tags.intersection({b"SHDR", b"SHEX"}):
            return "DXBC"
        return "Direct3D container, no recognized shader chunk"
    if data.startswith(b"\x03\x02\x23\x07") and len(data) >= 20 and len(data) % 4 == 0:
        return "SPIR-V"
    if re.match(rb"\s*#version\s+(?:[0-9]+\s+es|100)\b", data):
        return "GLSL ES source"
    return "unknown or engine-wrapped"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest="command", required=True)
    audit = subs.add_parser("references")
    audit.add_argument("root", type=Path)
    audit.add_argument("files", nargs="+")
    astc = subs.add_parser("astc-png")
    astc.add_argument("input", type=Path)
    astc.add_argument("output", type=Path)
    astc.add_argument("--alpha", type=Path)
    astc.add_argument("--channel", choices=("R", "G", "B", "A"), default="R")
    audio = subs.add_parser("fsb-info")
    audio.add_argument("input", type=Path)
    wav = subs.add_parser("fsb-wav")
    wav.add_argument("input", type=Path)
    wav.add_argument("output", type=Path)
    wav.add_argument("--sample", type=int, default=0)
    shader = subs.add_parser("shader-info")
    shader.add_argument("input", type=Path)
    args = parser.parse_args()
    if args.command == "references":
        result = audit_serialized(args.root, args.files)
        print(json.dumps(result, indent=2, ensure_ascii=True))
        return int(any(r["issues"] or r["opaque"] for r in result))
    if args.command == "astc-png":
        export_astc(args.input, args.output, args.alpha, args.channel)
    elif args.command == "fsb-info":
        codec, be, samples = fsb5(args.input.read_bytes())
        print(json.dumps(dict(codec=codec, big_endian=be, samples=[asdict(s) for s in samples]), indent=2))
    elif args.command == "fsb-wav":
        if args.input.resolve() == args.output.resolve():
            parser.error("FSB5 export would overwrite the input")
        export_pcm16(args.input.read_bytes(), args.output, args.sample)
    else:
        print(shader_payload(args.input.read_bytes()))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
