"""Reader of a binary AndroidManifest.xml (AXML, as aapt/aapt2 compile it).

parse(data) -> list of elements (depth, tag, {attr: (kind, value)}) in document
order, kind one of "string", "int", "bool", "float", "ref" (resource id), "raw".
Attribute names come from the string pool, or from the resource-id map when the
pool name is empty (obfuscated manifests).

app_info(data) -> the facts the Android host's PackageManager reports for the
app (package, versions, SDK levels, <meta-data>, permissions, components).

usage: python -I android_manifest.py AndroidManifest.xml|APK   (prints app_info as JSON)
"""
import json, struct, sys, zipfile

# android: attribute resource ids (frameworks/base/core/res/res/values/public.xml)
ATTR_IDS = {0x01010003: "name", 0x01010024: "value", 0x01010025: "resource", 0x0101021b: "versionCode",
            0x0101021c: "versionName", 0x0101020c: "minSdkVersion", 0x01010270: "targetSdkVersion",
            0x01010001: "label", 0x01010002: "icon", 0x01010010: "exported", 0x01010000: "theme",
            0x01010011: "process", 0x0101000f: "debuggable", 0x0101022b: "installLocation",
            0x01010572: "compileSdkVersion", 0x01010573: "compileSdkVersionCodename",
            0x01010271: "maxSdkVersion", 0x01010006: "permission", 0x01010026: "required"}


def _strings(data, p, hsize):
    count, _, flags, start = struct.unpack_from("<IIII", data, p + 8)
    offs = struct.unpack_from("<%dI" % count, data, p + hsize)
    base, out = p + start, []
    for o in offs:
        q = base + o
        if flags & 0x100:  # UTF-8: char count, byte count, bytes
            q += 2 if data[q] & 0x80 else 1
            n = data[q] & 0x7F
            if data[q] & 0x80:
                n = (n << 8) | data[q + 1]
                q += 1
            out.append(data[q + 1:q + 1 + n].decode("utf-8", "replace"))
        else:
            n = struct.unpack_from("<H", data, q)[0]
            if n & 0x8000:
                n = ((n & 0x7FFF) << 16) | struct.unpack_from("<H", data, q + 2)[0]
                q += 2
            out.append(data[q + 2:q + 2 + 2 * n].decode("utf-16-le", "replace"))
    return out


def _typed(strings, raw, dtype, d):
    if dtype == 0x03:
        return "string", strings[d] if d < len(strings) else ""
    if raw != 0xFFFFFFFF and raw < len(strings):
        return "string", strings[raw]
    if dtype == 0x12:
        return "bool", d != 0
    if dtype in (0x10, 0x11) or 0x1c <= dtype <= 0x1f:
        return "int", struct.unpack("<i", struct.pack("<I", d))[0]
    if dtype == 0x04:
        return "float", struct.unpack("<f", struct.pack("<I", d))[0]
    if dtype in (0x01, 0x02):
        return "ref", d
    return "raw", d


def parse(data):
    strings, resmap, out, depth, p = [], [], [], 0, 8
    while p + 8 <= len(data):
        ctype, hsize, size = struct.unpack_from("<HHI", data, p)
        if size == 0:
            break
        if ctype == 0x0001:
            strings = _strings(data, p, hsize)
        elif ctype == 0x0180:
            resmap = list(struct.unpack_from("<%dI" % ((size - hsize) // 4), data, p + hsize))
        elif ctype == 0x0102:
            name = struct.unpack_from("<I", data, p + 20)[0]
            astart, asize, acount = struct.unpack_from("<HHH", data, p + 24)
            attrs = {}
            for i in range(acount):
                a = p + 16 + astart + i * asize
                _, an, raw, _, _, dtype, d = struct.unpack_from("<IIIHBBI", data, a)
                key = strings[an] if an < len(strings) else ""
                if not key and an < len(resmap):
                    key = ATTR_IDS.get(resmap[an], "0x%08x" % resmap[an])
                attrs[key] = _typed(strings, raw, dtype, d)
            out.append((depth, strings[name], attrs))
            depth += 1
        elif ctype == 0x0103:
            depth -= 1
        p += size
    return out


def arsc_values(data, wanted):
    """Values of resource ids in a resources.arsc (default configuration first):
    {id: (kind, value)} for simple entries (string, int, bool, float, ref)."""
    out, strings = {}, []
    ctype, hsize, size = struct.unpack_from("<HHI", data, 0)
    p = hsize
    while p + 8 <= len(data):
        ctype, hsize, size = struct.unpack_from("<HHI", data, p)
        if size == 0:
            break
        if ctype == 0x0001 and not strings:
            strings = _strings(data, p, hsize)
        elif ctype == 0x0200:  # package
            pkg_id = struct.unpack_from("<I", data, p + 8)[0]
            q, end = p + hsize, p + size
            while q + 8 <= end:
                t, th, ts = struct.unpack_from("<HHI", data, q)
                if ts == 0:
                    break
                if t == 0x0201:  # type chunk: id, flags, res0, entryCount, entriesStart, config
                    type_id = data[q + 8]
                    flags = data[q + 9]
                    count, start = struct.unpack_from("<II", data, q + 12)
                    cfg_size = struct.unpack_from("<I", data, q + 20)[0]
                    is_default = not any(data[q + 24:q + 20 + cfg_size])
                    for e in range(count):
                        rid = (pkg_id << 24) | (type_id << 16) | e
                        if rid not in wanted or (rid in out and out[rid][2]):
                            continue
                        if flags & 0x01:  # sparse: not used by aapt2 for these
                            break
                        off = struct.unpack_from("<I", data, q + th + 4 * e)[0]
                        if off == 0xFFFFFFFF:
                            continue
                        ent = q + start + off
                        esize, eflags = struct.unpack_from("<HH", data, ent)
                        if eflags & 0x0001:  # complex (bag): not a simple value
                            continue
                        _, _, dtype, d = struct.unpack_from("<HBBI", data, ent + esize)
                        kind, val = _typed(strings, 0xFFFFFFFF, dtype, d)
                        out[rid] = (kind, val, is_default)
                q += ts
        p += size
    return {k: (v[0], v[1]) for k, v in out.items()}


def resolve_refs(info, arsc):
    """<meta-data android:value="@type/name">: the value Android's package parser stores
    (TypedArray resolves the reference); android:resource stays the resource id."""
    refs = {m["value"] for m in info["meta"] if m["kind"] == "ref"}
    for _ in range(4):  # references to references
        if not refs:
            break
        vals = arsc_values(arsc, refs)
        refs = set()
        for m in info["meta"]:
            if m["kind"] == "ref" and m["value"] in vals:
                m["ref"] = m.get("ref", m["value"])
                m["kind"], m["value"] = vals[m["value"]]
                if m["kind"] == "ref":
                    refs.add(m["value"])
    return info


def _v(attrs, key, default=None):
    return attrs[key][1] if key in attrs else default


def app_info(data):
    els = parse(data)
    info = {"package": None, "versionCode": 0, "versionName": None, "minSdk": 1, "targetSdk": 1,
            "application": {}, "meta": [], "permissions": [], "activities": [], "components": [], "launcher": None}
    stack, current_activity, current_component = [], None, None
    for depth, tag, attrs in els:
        del stack[depth:]
        stack.append(tag)
        parent = stack[-2] if len(stack) > 1 else None
        # <intent-filter> of a component, as PackageManager matches intents
        # against it: actions, categories and <data> attributes
        if tag == "intent-filter" and current_component is not None and len(stack) == 4:
            current_component.setdefault("filters", []).append(
                {"actions": [], "categories": [], "data": [], "priority": _v(attrs, "priority", 0)})
            continue
        if parent == "intent-filter" and current_component is not None and current_component.get("filters"):
            f = current_component["filters"][-1]
            if tag == "action":
                f["actions"].append(_v(attrs, "name"))
            elif tag == "category":
                f["categories"].append(_v(attrs, "name"))
            elif tag == "data":
                f["data"].append({k: _v(attrs, k) for k in ("scheme", "host", "port", "path", "pathPrefix",
                                                           "pathPattern", "mimeType") if k in attrs})
        if len(stack) <= 3:  # manifest > application > component: a new element at this level
            current_component = None
        if tag == "manifest":
            info["package"] = _v(attrs, "package")
            info["versionCode"] = _v(attrs, "versionCode", 0)
            info["versionName"] = _v(attrs, "versionName")
        elif tag == "uses-sdk":
            info["minSdk"] = _v(attrs, "minSdkVersion", 1)
            info["targetSdk"] = _v(attrs, "targetSdkVersion", info["minSdk"])
        elif tag == "uses-permission":
            info["permissions"].append(_v(attrs, "name"))
        elif tag == "application":
            info["application"] = {k: v for k, v in attrs.items()}
        elif tag == "meta-data" and parent == "application":
            if "value" in attrs:
                kind, val = attrs["value"]
            else:  # android:resource: Android stores the resource id itself
                kind, val = "int", attrs.get("resource", ("int", 0))[1]
            info["meta"].append({"name": _v(attrs, "name"), "kind": kind, "value": val})
        elif parent == "application" and tag in ("activity", "activity-alias", "service", "receiver", "provider"):
            name = _v(attrs, "name")
            current_component = dict(
                kind=tag, name=name, enabled=_v(attrs, "enabled", True),
                exported=_v(attrs, "exported"), authorities=_v(attrs, "authorities"),
                permission=_v(attrs, "permission"), readPermission=_v(attrs, "readPermission"),
                writePermission=_v(attrs, "writePermission"),
                grantUriPermissions=_v(attrs, "grantUriPermissions", False),
                # android:theme="@style/..." is a resource id; 0 = the application's theme
                theme=attrs["theme"][1] if attrs.get("theme", ("", 0))[0] == "ref" else 0, filters=[],
                # providers: the order and process ActivityThread.installContentProviders uses
                initOrder=_v(attrs, "initOrder", 0), process=_v(attrs, "process"))
            if tag == "activity-alias" and "targetActivity" in attrs:
                current_component["targetActivity"] = _v(attrs, "targetActivity")
            info["components"].append(current_component)
            if tag in ("activity", "activity-alias"):
                current_activity = name
                info["activities"].append(name)
        if tag == "category" and _v(attrs, "name") == "android.intent.category.LAUNCHER" and "activity" in stack[-3:-1] + ["activity-alias"]:
            info["launcher"] = info["launcher"] or current_activity
    return info


def read(path):
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            return z.read("AndroidManifest.xml")
    return open(path, "rb").read()


def apk_app_info(apk):
    """app_info of an APK, with <meta-data> references resolved from its resources.arsc."""
    with zipfile.ZipFile(apk) as z:
        info = app_info(z.read("AndroidManifest.xml"))
        if "resources.arsc" in z.namelist():
            resolve_refs(info, z.read("resources.arsc"))
    return info


if __name__ == "__main__":
    src = sys.argv[1]
    info = apk_app_info(src) if zipfile.is_zipfile(src) else app_info(read(src))
    print(json.dumps(info, indent=1, ensure_ascii=False, default=str))
