"""Names the libil2cpp internal-call implementations in a game's
libil2cpp.so. Unity binds corlib icalls at build time (libil2cpp.icalls), so
the managed extern method compiles to a trampoline -- a lone `b impl` -- and
impl is the C++ function the .icalls file names for that signature.

Merges the result into runtime_names.json (source "icall").

usage: python -I icall_names.py GAME.so methods.json libil2cpp.icalls runtime_names.json
"""
import json, os, re, sys
import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image


def main():
    so, methods_path, icalls_path, names_path = sys.argv[1:5]
    src_root = os.path.dirname(os.path.abspath(icalls_path))
    img = Image(so)
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    table = {}
    headers = {}  # Unity 2021+: ">path/to/header.h" lines name the header of the icalls below
    current_header = None
    for line in open(icalls_path, encoding="utf-8"):
        line = line.strip()
        if line.startswith(">"):
            current_header = line[1:].strip()
            continue
        if not line or line.startswith(("#", "//")) or " " not in line:
            continue
        sig, _, cpp = line.rpartition(" ")
        table[sig] = cpp
        if current_header:
            headers[cpp] = current_header
    methods = json.load(open(methods_path))
    names = json.load(open(names_path))
    t0, t1 = img.sections[".text"]
    found = conflicts = 0
    candidates = {}  # impl address -> {qualified: sig}
    for m in methods:
        cpp = table.get(m["sig"])
        if not cpp:
            continue
        # trampoline: up to 5 argument adjustments (bool/int narrowing,
        # register moves), then `b impl`
        ins = list(md.disasm_lite(img.read(m["addr"], 24), m["addr"]))
        k = 0
        while k < len(ins) and k < 5 and ins[k][2] in ("mov", "and", "sxtw", "uxtw", "sxtb", "uxtb", "sxth", "uxth", "ubfx", "sbfx", "orr"):
            k += 1
        if k >= len(ins) or ins[k][2] != "b" or not ins[k][3].startswith("#0x"):
            continue
        impl = int(ins[k][3][1:], 16)
        if not t0 <= impl < t1:
            continue
        key = "%#x" % impl
        # entries in il2cpp::icalls, or global C functions (ves_icall_*)
        qualified = cpp if (cpp.startswith("ves_icall") or "::" not in cpp) else "il2cpp::icalls::" + cpp
        candidates.setdefault(key, {})[qualified] = m["sig"]

    for key, cands in candidates.items():
        old = names.get(key)
        if len(cands) > 1:
            # Icalls that are empty on ARM (IL2CPP_NOT_IMPLEMENTED_ICALL +
            # IL2CPP_UNREACHABLE compile to nothing) share the address of the
            # function placed after them. The real one is the only candidate
            # with a body; when that is not clear-cut the address stays unnamed.
            real = [q for q in cands if not empty_in_source(src_root, q)]
            print("  note: %s is the target of %d icalls (%s); %s" % (
                key, len(cands), ", ".join(q.split("::")[-1] for q in cands),
                "bound to " + real[0] if len(real) == 1 else "ambiguous, left unbound"))
            if len(real) != 1:
                if old and old.get("why", "").startswith("icall"):
                    names.pop(key)
                continue
            qualified, why = real[0], "icall-alias"
        else:
            qualified, why = next(iter(cands)), "icall"
        if old and not old.get("why", "").startswith("icall") and old["name"] != qualified:
            conflicts += 1
        names[key] = {"name": qualified, "why": why, "icall": cands[qualified]}
        cpp_short = qualified.replace("il2cpp::icalls::", "")
        if cpp_short in headers:
            names[key]["header"] = headers[cpp_short]
        found += 1
    json.dump(names, open(names_path, "w"), indent=1)
    print("icall implementations named: %d (%d replaced a call-graph guess), table has %d entries" % (found, conflicts, len(table)))


def empty_in_source(src_root, qualified):
    """True when the icall's definition only raises 'not implemented'."""
    pos = source_position(src_root, qualified)
    if not pos:
        return False
    lines = open(pos[0], encoding="utf-8", errors="replace").read().split("\n")
    depth, seen, body = 0, False, []
    for line in lines[pos[1]:pos[1] + 80]:
        depth += line.count("{") - line.count("}")
        seen |= "{" in line
        body.append(line)
        if seen and depth <= 0:
            break
    text = "\n".join(body[1:])
    code = [l.strip() for l in text.split("\n") if l.strip() and not l.strip().startswith("//") and l.strip() not in ("{", "}")]
    return bool(code) and all(("NOT_IMPLEMENTED" in l or "UNREACHABLE" in l or l.startswith("return")) for l in code) \
        and any("NOT_IMPLEMENTED" in l for l in code)


_src_cache = {}


def source_position(src_root, qualified):
    """(file, line) of the definition of an icall implementation in libil2cpp."""
    if qualified in _src_cache:
        return _src_cache[qualified]
    short = qualified.replace("il2cpp::icalls::", "")
    parts = short.split("::")
    needle = (parts[-2] + "::" + parts[-1]) if len(parts) >= 2 else parts[-1]
    pat = re.compile(re.escape(needle) + r"\s*\(")
    result = None
    for dirpath, _, files in os.walk(src_root):
        for f in files:
            if not f.endswith(".cpp"):
                continue
            p = os.path.join(dirpath, f)
            for i, line in enumerate(open(p, encoding="utf-8", errors="replace")):
                if pat.search(line) and not line.strip().endswith(";"):
                    result = (p, i)
                    break
            if result:
                break
        if result:
            break
    _src_cache[qualified] = result
    return result


if __name__ == "__main__":
    main()
