"""Modular compatibility layer for engine-fork serialized data, any SerializedFile format
(dur.bat experimental, priority 5). In place on a COPY of the data (e.g. run/GAME_diag/..._Data).

    python tools/fork_compat.py DATA_DIR --version 2022.3.30f1 [--dry-run] [--report OUT.json]

Each handler targets one class whose fork layout differs from the official one of --version.
An object is rewritten only when
  1. the official type tree does NOT fill it exactly (stock objects are never touched), and
  2. the handler's result fills the official tree exactly, byte for byte.
Rewritten objects are appended to the data region (all other objects keep their offsets and
bytes); the metadata is re-serialized by sf_format in the file's own format and re-read.

Handlers (evidence in PROGRESSO_FREEFIRE2026.md):
  ResourceManager (147)  extra int32 = total dependency count between m_Container and
                         m_DependentAssets (derived data: lossless) - unity_data.
  AnimationClip (74)     16-bit StreamedClip / DenseClip of the fork -> official float clips
                         (decoded from the fork's own sampler) - animation_clip_compat.
  CharacterController    12 trailing bytes after the official fields (a Vector3, (0,1,0) in
  (143)                  every object seen: fork-only field). Dropped: LOSSY for the fork's
                         feature, required for the official reader; counted separately.
"""
import argparse
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from sf_format import SFError, read_sf, write_sf  # noqa: E402
from serialized_analyzer import walk  # noqa: E402


def fills(node, raw):
    from animation_clip_compat import Out
    try:
        return walk(node, 0, raw, len(raw)) == len(raw)
    except (Out, struct.error):
        return False


def prefix_end(node, raw):
    from animation_clip_compat import Out
    try:
        return walk(node, 0, raw, len(raw))
    except (Out, struct.error):
        return None


def h_resource_manager(node, raw):
    import unity_data
    kind, at = unity_data._resource_manager_layout(raw, 0, len(raw))
    if kind != "counted":
        return None, None
    return raw[:at] + raw[at + 4:], "lossless"


def _insert_empty_muscle(node, raw):
    """animation_clip_compat.convert's rule: the fork omits m_MuscleClip when
    m_MuscleClipSize is 0; the official tree then fills only with it serialized empty."""
    import animation_clip_compat as acc
    muscle = acc.child(node, "m_MuscleClip")
    marks = {}
    if muscle is None or not acc.fills(node, raw, skip="m_MuscleClip", marks=marks) or "m_MuscleClip" not in marks \
            or struct.unpack_from("<I", raw, marks["m_MuscleClipSize"])[0] != 0:
        return None
    at = marks["m_MuscleClip"]
    return raw[:at] + bytes(acc.empty_size(muscle, at) - at) + raw[at:]


def _flag15_to_31(raw, at):
    """The 2026 fork marks 16-bit curves with bit 15 of curveCount (0x8000 | n) where the
    2018 fork used bit 31; animation_clip_compat expects bit 31."""
    cc = struct.unpack_from("<I", raw, at)[0]
    if cc & 0xFFFF8000 != 0x8000:
        return None
    b = bytearray(raw)
    struct.pack_into("<I", b, at, (cc & 0x7FFF) | 0x80000000)
    return bytes(b)


def fork_clip_any_flag(node, raw):
    import animation_clip_compat as acc
    new, changed = raw, False
    for field in ("m_StreamedClip", "m_DenseClip"):
        marks = {}
        acc.fills(node, new, marks=marks)
        if field not in marks:
            return None
        p = marks[field]
        try:
            if field == "m_StreamedClip":
                at = p + 4 + 4 * struct.unpack_from("<i", new, p)[0]
                fn = acc.streamed16
            else:
                at = p + 4
                fn = acc.dense16
            cand = _flag15_to_31(new, at)
        except struct.error:
            return None
        out = fn(cand, p) if cand is not None else fn(new, p)
        if out is not None:
            new, changed = out, True
    return new if changed and fills(node, new) else None


def h_animation_clip(node, raw):
    import animation_clip_compat as acc
    new = acc.fork_clip(node, raw) or fork_clip_any_flag(node, raw)
    if new is not None:
        return new, "lossless (clip 16 bits do fork decodificado)"
    new = _insert_empty_muscle(node, raw)
    if new is not None and fills(node, new):
        return new, "lossless (m_MuscleClip vazio omitido pelo fork)"
    if new is not None:  # both fork changes in the same clip
        new2 = acc.fork_clip(node, new) or fork_clip_any_flag(node, new)
        if new2 is not None:
            return new2, "lossless (m_MuscleClip vazio + clip 16 bits)"
    return None, None


def h_trailing(n_bytes):
    def h(node, raw):
        end = prefix_end(node, raw)
        if end is not None and len(raw) - end == n_bytes:
            return raw[:end], "lossy (campo exclusivo do fork removido)"
        return None, None
    return h


HANDLERS = {147: ("ResourceManager", h_resource_manager), 74: ("AnimationClip", h_animation_clip),
            143: ("CharacterController", h_trailing(12))}


def process(data_dir, version, dry_run=False):
    from UnityPy.helpers import Tpk
    from UnityPy.helpers.UnityVersion import UnityVersion
    uv = UnityVersion.from_str(version)
    nodes = {c: Tpk.get_typetree_node(c, uv) for c in HANDLERS}
    rep = {c: {"classe": n, "stock": 0, "convertidos": 0, "sem_conversao": 0, "tipo": set(), "exemplos": []}
           for c, (n, _) in HANDLERS.items()}
    files_changed = 0
    for root, _, fs in os.walk(data_dir):
        for f in fs:
            p = os.path.join(root, f)
            with open(p, "rb") as h:
                head = h.read(20)
            if len(head) < 20 or not 9 <= struct.unpack_from(">I", head, 8)[0] <= 30:
                continue
            d = open(p, "rb").read()
            try:
                sf = read_sf(d)
            except SFError:
                continue
            if sf.type_tree or not sf.little or not any(o.class_id in HANDLERS for o in sf.objects):
                continue
            data = bytearray(d[sf.data_offset:])
            changed = False
            for o in sf.objects:
                if o.class_id not in HANDLERS:
                    continue
                r = rep[o.class_id]
                raw = bytes(data[o.start:o.start + o.size])
                node = nodes[o.class_id]
                if fills(node, raw):
                    r["stock"] += 1
                    continue
                new, kind = HANDLERS[o.class_id][1](node, raw)
                if new is None or not fills(node, new):
                    r["sem_conversao"] += 1
                    if len(r["exemplos"]) < 5:
                        r["exemplos"].append({"arquivo": os.path.relpath(p, data_dir), "path_id": o.path_id,
                                              "tamanho": o.size})
                    continue
                r["convertidos"] += 1
                r["tipo"].add(kind)
                if len(new) <= o.size:  # in place, padding after (other objects keep offsets)
                    data[o.start:o.start + o.size] = new + bytes(o.size - len(new))
                else:
                    start = (len(data) + 15) & ~15
                    data += bytes(start - len(data)) + new
                    o.start = start
                o.size = len(new)
                changed = True
            if changed and not dry_run:
                out = write_sf(sf, sf.version, bytes(data))
                back = read_sf(out)
                for a, b in zip(sf.objects, back.objects):
                    if (a.path_id, a.start, a.size) != (b.path_id, b.start, b.size):
                        raise SFError("verification failed in " + p)
                with open(p, "wb") as w:
                    w.write(out)
                files_changed += 1
    for r in rep.values():
        r["tipo"] = sorted(r["tipo"])
    return {"versao": version, "arquivos_alterados": files_changed, "classes": list(rep.values())}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("data_dir")
    ap.add_argument("--version", required=True)
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--report")
    a = ap.parse_args()
    rep = process(a.data_dir, a.version, a.dry_run)
    print(json.dumps(rep, ensure_ascii=False, indent=1))
    if a.report:
        json.dump(rep, open(a.report, "w", encoding="utf-8"), ensure_ascii=False, indent=1)


if __name__ == "__main__":
    main()
