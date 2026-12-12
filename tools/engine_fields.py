"""Which serialized fields of newer Unity versions an engine fork carries (priority 4).

    python tools/engine_fields.py FORK_libunity.so OFFICIAL_libunity.so BASE_VERSION OUT.json VERSION...

For every class of interest the official type trees (UnityPy's database) of BASE_VERSION and of
each later VERSION are compared; a field that first appears in a later version is looked up, as
an exact NUL-terminated string, in the fork's libunity.so and in the official libunity.so of the
base version. A field present in the fork and absent from the official binary is evidence that
the fork serializes it (Transfer() names every field with a string literal). Read only.
"""
import json
import re
import sys

CLASSES = {1: "GameObject", 4: "Transform", 21: "Material", 23: "MeshRenderer", 28: "Texture2D", 43: "Mesh",
           48: "Shader", 64: "MeshCollider", 65: "BoxCollider", 74: "AnimationClip", 83: "AudioClip",
           89: "Cubemap", 108: "Light", 20: "Camera", 120: "LineRenderer", 96: "TrailRenderer",
           135: "SphereCollider", 136: "CapsuleCollider", 54: "Rigidbody", 137: "SkinnedMeshRenderer",
           157: "LightmapSettings", 198: "ParticleSystem", 199: "ParticleSystemRenderer", 213: "Sprite",
           104: "RenderSettings", 95: "Animator", 30: "GraphicsSettings", 129: "PlayerSettings",
           141: "BuildSettings", 147: "ResourceManager", 142: "AssetBundle", 212: "SpriteRenderer", 82: "AudioSource"}


def fields(node, prefix=""):
    out = set()
    for c in node.m_Children or []:
        out.add(c.m_Name)
        out |= fields(c)
    return out


def strings(path):
    d = open(path, "rb").read()
    return set(m.group(1).decode("latin1") for m in re.finditer(rb"(?<=\0)([A-Za-z_][\w ]{2,60})\0", d))


def main():
    fork, official, base, out = sys.argv[1:5]
    versions = sys.argv[5:]
    from UnityPy.helpers import Tpk
    from UnityPy.helpers.UnityVersion import UnityVersion
    fs, os_ = strings(fork), strings(official)
    res = {"fork": fork, "oficial": official, "base": base, "classes": {}}
    for cid, name in CLASSES.items():
        try:
            bf = fields(Tpk.get_typetree_node(cid, UnityVersion.from_str(base)))
        except Exception:
            continue
        seen, per = set(bf), []
        for v in versions:
            try:
                vf = fields(Tpk.get_typetree_node(cid, UnityVersion.from_str(v)))
            except Exception:
                continue
            new = sorted(vf - seen)
            seen |= vf
            for f in new:
                per.append({"campo": f, "desde": v, "no_fork": f in fs, "no_oficial": f in os_})
        removed = sorted(bf - set().union(*[fields(Tpk.get_typetree_node(cid, UnityVersion.from_str(versions[-1])))]))
        res["classes"][name] = {"novos": per, "removidos_ate_%s" % versions[-1]: removed,
                                "evidencia_fork": [p["campo"] + " (" + p["desde"] + ")" for p in per
                                                   if p["no_fork"] and not p["no_oficial"]]}
    json.dump(res, open(out, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    for name, r in res["classes"].items():
        if r["evidencia_fork"]:
            print("%-24s %s" % (name, ", ".join(r["evidencia_fork"])))


if __name__ == "__main__":
    main()
