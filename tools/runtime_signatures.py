"""Names runtime functions the reference build does not identify, by what they do.

The matcher (match_runtime_elf.py) pairs functions by call order and literals. Short
functions the game's compiler inlined differently stay unnamed. The ones below have
a body no other libil2cpp function has: an exact sequence of named callees plus a constant,
a store or a literal taken from the Unity sources. Addresses and game names play no part.

A rule names a function only when exactly one unnamed function of the image satisfies it and
no function already has that name. Anything else is reported and left unnamed.

usage: python -I runtime_signatures.py GAME.so functions.json generated.json runtime_names.json
"""
import json
import os
import sys

import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image  # noqa: E402
from elf_plt import plt_names  # noqa: E402

OS_GET_LAST_ERROR = "_ZN6il2cpp2os9LastError12GetLastErrorEv"
DOMAIN_CURRENT = "_ZN6il2cpp2vm6Domain10GetCurrentEv"
THREAD_ATTACH = "_ZN6il2cpp2vm6Thread6AttachEP12Il2CppDomain"
THREAD_CURRENT = {"pthread_getspecific", "_ZN6il2cpp2vm6Thread7CurrentEv"}
THREAD_STATIC = {"pthread_getspecific", "_ZN6il2cpp2vm6Thread19GetThreadStaticDataEi"}
UNWIND = {"__stack_chk_fail", "_Unwind_Resume", "__clang_call_terminate"}


class Function:
    def __init__(self, calls, code, literals):
        self.calls, self.code, self.literals = calls, code, literals  # callee names (None: unnamed)

    def has(self, *names):
        return all(n in self.calls for n in names)


def store_last_error(f):
    """vm/LastError.cpp: os::LastError::GetLastError(), then the result stored in a thread static."""
    return (len(f.calls) == 2 and f.calls[0] == OS_GET_LAST_ERROR and f.calls[1] in THREAD_STATIC
            and any(mn == "str" and op.startswith("w") for mn, op in f.code))


def scoped_attacher(f):
    """vm/ScopedThreadAttacher.cpp: m_AttachedThread = NULL; if (!Thread::Current())
    m_AttachedThread = Thread::Attach(Domain::GetCurrent())."""
    return (len(f.calls) == 3 and f.calls[0] in THREAD_CURRENT and f.calls[1:] == [DOMAIN_CURRENT, THREAD_ATTACH]
            and ("str", "xzr, [x0]") in f.code and any(mn == "str" and op.startswith("x0, [x") for mn, op in f.code))


def ticks_monotonic(f):
    """os/Posix/Time.cpp: clock_getres once, clock_gettime scaled to 100 ns (seconds * 10000000),
    gettimeofday as the fallback. The millisecond and date versions lack clock_getres or the scale."""
    calls = [c for c in f.calls if c not in UNWIND]
    low = any(mn in ("mov", "movz") and op.endswith("#0x9680") for mn, op in f.code)
    high = any(mn == "movk" and op.endswith("#0x98, lsl #16") for mn, op in f.code)
    return sorted(set(map(str, calls))) == ["clock_getres", "clock_gettime", "gettimeofday"] and low and high


def append_assembly_name(f):
    """vm/Type.cpp: parses the UTF-8 name, appends ", " and the image name, makes a new string."""
    return (f.calls[:2] == ["_ZN6il2cpp5utils11StringUtils8GetCharsEP12Il2CppString",
                            "_ZN6il2cpp5utils11StringUtils11Utf16ToUtf8EPKDs"]
            and f.has("_ZN6il2cpp2vm14TypeNameParser5ParseEb", "_ZN6il2cpp2vm6String10NewWrapperEPKc")
            and ", " in f.literals)


def threadpool_begin_invoke(f):
    """mono/ThreadPool/threadpool-ms.cpp: builds the async call for a delegate and enqueues it."""
    return f.has("_ZN6il2cpp2vm5Class17GetMethodFromNameEP11Il2CppClassPKci",
                 "_ZN6il2cpp2vm10Reflection15GetMethodObjectEPK10MethodInfoP11Il2CppClass",
                 "_ZN6il2cpp2vm7Runtime17GetDelegateInvokeEP11Il2CppClass",
                 "_Z31threadpool_ms_enqueue_work_itemP12Il2CppDomainP12Il2CppObject")


RULES = [  # name, largest size in bytes, rule
    ("_ZN6il2cpp2vm9LastError14StoreLastErrorEv", 128, store_last_error),
    ("custom:ScopedThreadAttacherCtor", 96, scoped_attacher),
    ("_ZN6il2cpp2os4Time31GetTicks100NanosecondsMonotonicEv", 400, ticks_monotonic),
    ("_ZN6il2cpp2vm4Type29AppendAssemblyNameIfNecessaryEP12Il2CppStringPK10MethodInfo", 1400, append_assembly_name),
    ("_Z26threadpool_ms_begin_invokeP12Il2CppDomainP12Il2CppObjectP10MethodInfoPPv", 1200, threadpool_begin_invoke),
]
ALIASES = {"custom:ScopedThreadAttacherCtor": ("_ZN6il2cpp2vm20ScopedThreadAttacherC1Ev",
                                               "_ZN6il2cpp2vm20ScopedThreadAttacherC2Ev")}


def read_function(img, md, addr, size, names):
    calls, code, literals, page = [], [], set(), {}
    for pc, _, mn, op in md.disasm_lite(img.read(addr, size), addr):
        code.append((mn, op))
        if mn in ("bl", "b") and op.startswith("#0x"):
            t = int(op[1:], 16)
            if not addr <= t < addr + size:
                calls.append(names.get(t))
        elif mn in ("blr", "br"):
            calls.append(None)
        elif mn == "adrp":
            reg, imm = op.split(", #")
            page[reg] = int(imm, 16)
        elif mn == "add":
            p = op.split(", ")
            if len(p) == 3 and p[1] in page and p[2].startswith("#"):
                try:
                    literals.add(img.read(page[p[1]] + int(p[2][1:], 0), 64).split(b"\0")[0].decode("latin-1"))
                except Exception:
                    pass
    return Function(calls, code, literals)


def find(img, functions, names):
    """{address: (name, evidence)} and the rules that did not single out one function."""
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    taken = set(names.values())
    rules = [r for r in RULES if r[0] not in taken and not taken & set(ALIASES.get(r[0], ()))]
    hits = {r[0]: [] for r in rules}
    limit = max((r[1] for r in rules), default=0)
    for addr, size in functions:
        if size > limit or addr in names:
            continue
        f = None
        for name, largest, rule in rules:
            if size <= largest:
                f = f or read_function(img, md, addr, size, names)
                if rule(f):
                    hits[name].append(addr)
    found = {h[0]: (name, " ".join(next(r[2] for r in rules if r[0] == name).__doc__.split()))
             for name, h in hits.items() if len(h) == 1}
    return found, {name: h for name, h in hits.items() if len(h) != 1}


def main():
    so, functions_path, generated_path, names_path = sys.argv[1:5]
    img = Image(so)
    doc = json.load(open(names_path))
    names = plt_names(img.elf)
    names.update({int(k, 16): v["name"] for k, v in doc.items()})
    generated = set(json.load(open(generated_path))["generated"])
    functions = [(f["addr"], f["size"]) for f in json.load(open(functions_path))["functions"]
                 if f["sec"] == ".text" and f["addr"] not in generated]
    found, missed = find(img, functions, names)
    for addr, (name, evidence) in sorted(found.items()):
        doc["%#x" % addr] = {"name": name, "why": "signature", "evidence": evidence}
        print("  signature: %#x -> %s" % (addr, name))
    for name, hits in missed.items():
        print("  signature: %s not named (%d candidates)" % (name, len(hits)))
    json.dump(doc, open(names_path, "w"), indent=1)
    print("runtime functions named by signature:", len(found))


if __name__ == "__main__":
    main()
