"""Adapter between the P/Invoke ABI an Android build expects and the official
Windows build of the same native plugin (SWIG-generated C# bindings).

SWIG names overloads by their position (CSharp_LoadBank__SWIG_3) and the
position differs per platform when a platform has extra overloads (Windows
adds wchar_t ones); strings are UTF-8 (LPStr) on Android and UTF-16 (LPWStr)
on Windows where the native API takes the OS character type. The game's IL2CPP
code was compiled against the Android declarations, so the Windows DLL cannot
replace the Android library as is: the same names would reach other signatures.

From the vendor's two generated PINVOKE files (same SDK version) this pairs
each Android declaration with the Windows one of the same C# signature
(order-preserving alignment, strings compared as strings) and generates a DLL
exporting the Android entry points:
  * identical ABI            -> a jmp thunk to the Windows export (no code)
  * LPStr vs LPWStr strings  -> a typed wrapper converting UTF-8 <-> UTF-16
  * OS-string getters        -> the Windows getter returns wchar_t*, the Android
                                C# reads char*: converted to UTF-8
  * asset paths              -> relative paths name APK assets on Android; on the
                                host they live in <Game>_Data/StreamingAssets
  * no Windows counterpart   -> generated only from an explicit table of
                                documented platform-only entries (each call
                                logged); any other one is left out and reported.

The official DLL is loaded by full path from the adapter's own folder.
"""
import difflib, os, re, subprocess, sys

DECL = re.compile(
    r'\[global::System\.Runtime\.InteropServices\.DllImport\("(?P<lib>[^"]+)",\s*EntryPoint="(?P<entry>[^"]+)"\)\]\s*'
    r'(?P<retattr>\[return:[^\]]*\]\s*)?'
    r'(?:public|private|internal) static extern (?P<ret>[\w.:<>\[\]]+) (?P<name>\w+)\((?P<params>.*?)\);[ \t}]*$', re.M)


def split_params(s):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
            continue
        depth += ch in "[(<"
        depth -= ch in "])>"
        cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def parse_param(p):
    m = re.search(r"UnmanagedType\.(\w+)", p)
    sub = re.search(r"ArraySubType\s*=\s*(?:global::)?(?:System\.Runtime\.InteropServices\.)?UnmanagedType\.(\w+)", p)
    marshal = m.group(1) if m else None
    if marshal == "LPArray" and sub:
        marshal = sub.group(1)
    p = re.sub(r"\[[^\]]+\]", "", p).replace("global::", "").strip()  # attributes, not "[]"
    p = re.sub(r"\s+\[\]", "[]", p)  # "string [] x"
    parts = p.split()
    mod = parts[0] if parts[0] in ("out", "ref") else ""
    typ = parts[1] if mod else parts[0]
    return {"mod": mod, "type": typ, "marshal": marshal}


def parse(path):
    text = open(path, encoding="utf-8-sig").read()
    decls = []
    for m in DECL.finditer(text):
        retm = re.search(r"UnmanagedType\.(\w+)", m.group("retattr") or "")
        decls.append({"entry": m.group("entry"), "name": m.group("name"), "lib": m.group("lib"),
                      "ret": m.group("ret").replace("global::", ""), "retmarshal": retm.group(1) if retm else None,
                      "params": [parse_param(p) for p in split_params(m.group("params"))]})
    return decls, text.count("DllImport(")


def base(entry):
    return re.sub(r"__SWIG_\d+$", "", entry)


def key(d):
    """C# signature: base name, return and parameter types (strings as strings)."""
    return (base(d["entry"]), d["ret"], tuple((p["mod"], p["type"]) for p in d["params"]))


def pair(android, windows):
    sm = difflib.SequenceMatcher(a=[key(d) for d in android], b=[key(d) for d in windows], autojunk=False)
    pairs = {}
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal":
            for k in range(i2 - i1):
                pairs[i1 + k] = j1 + k
    used = set(pairs.values())
    by_key = {}
    for j, d in enumerate(windows):
        if j not in used:
            by_key.setdefault(key(d), []).append(j)
    for i, d in enumerate(android):
        if i not in pairs and len(by_key.get(key(d), [])) == 1:
            pairs[i] = by_key[key(d)].pop()
    return pairs


def strings_of(d):
    s = [p["marshal"] or "LPStr" for p in d["params"] if p["type"] in ("string", "string[]")]
    if d["ret"] == "string":
        s.append(d["retmarshal"] or "LPStr")
    return s


def classify(android, windows, os_getters=(), asset_paths=()):
    pairs = pair(android, windows)
    rows = []
    for i, a in enumerate(android):
        j = pairs.get(i)
        w = windows[j] if j is not None else None
        if w is None:
            rows.append(("missing", a, None))
        elif a["entry"] in os_getters:
            rows.append(("os-getter", a, w))
        elif strings_of(a) != strings_of(w) or a["entry"] in asset_paths:
            rows.append(("convert", a, w))
        else:
            rows.append(("forward", a, w))
    return rows


# ---- code generation -------------------------------------------------------------

CTYPES = {"int": "int32_t", "uint": "uint32_t", "short": "int16_t", "ushort": "uint16_t", "byte": "uint8_t",
          "sbyte": "int8_t", "long": "int64_t", "ulong": "uint64_t", "float": "float", "double": "double",
          "bool": "int32_t", "System.IntPtr": "void*", "IntPtr": "void*", "void": "void", "char": "uint16_t"}


def ctype(p, side):
    if p["type"] == "string":
        return "const wchar_t*" if side == "w" and p["marshal"] == "LPWStr" else "const char*"
    if p["type"] == "string[]":
        return "const wchar_t* const*" if side == "w" and p["marshal"] == "LPWStr" else "const char* const*"
    if p["mod"] or p["type"].endswith("[]"):
        return "void*"
    return CTYPES.get(p["type"], "void*")


def rtype(d, side):
    if d["ret"] == "string":
        return "wchar_t*" if side == "w" and d["retmarshal"] == "LPWStr" else "char*"
    return CTYPES.get(d["ret"], "void*")


HEADER = r'''// Generated by tools/pinvoke_adapter.py. Do not edit.
// Exports the Android P/Invoke ABI of %(lib)s on top of the official Windows
// build (%(target)s), loaded from this DLL's folder.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <vector>

extern "C" void* g_targets[%(n)d] = {};
static HMODULE g_target;

static void Report(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fprintf(stderr, "UnityRecomp: %(lib)s adapter: %%s\n", buf);
    fflush(stderr);
    OutputDebugStringA(buf);
}

static std::wstring Wide(const char* s)
{
    if (!s)
        return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1)
        MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

static std::string Narrow(const wchar_t* s)
{
    if (!s)
        return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    std::string r(n > 0 ? n - 1 : 0, '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, s, -1, &r[0], n, nullptr, nullptr);
    return r;
}

// A string the native side may keep (struct members): kept for the process.
static const wchar_t* Kept(const char* s)
{
    if (!s)
        return nullptr;
    static std::mutex lock;
    static std::set<std::wstring> kept;
    std::lock_guard<std::mutex> guard(lock);
    return kept.insert(Wide(s)).first->c_str();
}

// A converted string returned to managed code that copies it at once.
static const char* Returned(const wchar_t* s)
{
    if (!s)
        return nullptr;
    thread_local std::string ring[8];
    thread_local unsigned next;
    std::string& slot = ring[next++ %% 8];
    slot = Narrow(s);
    return slot.c_str();
}

// Android: a relative path names the APK's assets; on the host they are the
// player's StreamingAssets folder (<Game>_Data/StreamingAssets).
static std::wstring AssetPath(const char* s)
{
    std::wstring p = Wide(s);
    if (!s || !*s || p.size() > 1 && p[1] == L':' || p[0] == L'/' || p[0] == L'\\')
        return p;
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring e(exe, n);
    size_t slash = e.find_last_of(L"\\/"), dot = e.find_last_of(L'.');
    std::wstring root = e.substr(0, dot != std::wstring::npos && dot > slash ? dot : e.size()) + L"_Data\\StreamingAssets\\";
    std::wstring full = root + p;
    for (auto& c : full)
        if (c == L'/')
            c = L'\\';
    static std::once_flag once;
    std::call_once(once, [&] { Report("asset path '%%s' -> '%%s'", s, Narrow(full.c_str()).c_str()); });
    return full;
}

struct WideArray
{
    std::vector<std::wstring> s;
    std::vector<const wchar_t*> p;
    WideArray(const char* const* a, uint32_t n)
    {
        for (uint32_t i = 0; a && i < n; ++i)
            s.push_back(Wide(a[i]));
        for (auto& x : s)
            p.push_back(x.c_str());
    }
    const wchar_t* const* get() { return s.empty() ? nullptr : p.data(); }
};

static void PlatformOnly(const char* entry, const char* why)
{
    static std::mutex lock;
    static std::set<std::string> seen;
    std::lock_guard<std::mutex> guard(lock);
    if (seen.insert(entry).second)
        Report("%%s: Android-only setting, no Windows counterpart (%%s); the Windows platform defaults apply", entry, why);
}

static const char* const kTargetNames[%(n)d] = {
%(names)s
};

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring dir(path, n);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    g_target = LoadLibraryExW((dir + L"%(target)s").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_target)
    {
        Report("cannot load %(target)s from %%s (error %%lu)", Narrow(dir.c_str()).c_str(), GetLastError());
        return FALSE;
    }
    int missing = 0;
    for (int i = 0; i < %(n)d; ++i)
    {
        g_targets[i] = reinterpret_cast<void*>(GetProcAddress(g_target, kTargetNames[i]));
        if (!g_targets[i])
        {
            Report("%(target)s does not export %%s", kTargetNames[i]);
            ++missing;
        }
    }
    if (missing)
        return FALSE;
    Report("%%d entry points of %(target)s", %(n)d);
    return TRUE;
}

'''


def generate(rows, lib, target, out_dir, platform_only, keep_setters=True):
    """Writes adapter.cpp, thunks.asm, adapter.def; returns the export list."""
    targets, exports, cpp, asm = [], [], [], []
    for kind, a, w in rows:
        if kind == "missing":
            if a["entry"] in platform_only and a["ret"] == "void":
                params = ", ".join("%s a%d" % (ctype(p, "a"), i) for i, p in enumerate(a["params"]))
                cpp.append('extern "C" void %s(%s) { PlatformOnly("%s", "%s"); }\n'
                           % (a["entry"], params or "void", a["entry"], platform_only[a["entry"]]))
                exports.append(a["entry"])
            continue
        idx = len(targets)
        targets.append(w["entry"])
        exports.append(a["entry"])
        if kind == "forward":
            asm.append("%s PROC\n    jmp qword ptr [g_targets + %d]\n%s ENDP\n" % (a["entry"], 8 * idx, a["entry"]))
            continue
        # typed wrapper
        aparams = ", ".join("%s a%d" % (ctype(p, "a"), i) for i, p in enumerate(a["params"]))
        wsig = ", ".join(ctype(p, "w") for p in w["params"])
        pre, args = [], []
        setter = keep_setters and a["entry"].endswith("_set")
        for i, (pa, pw) in enumerate(zip(a["params"], w["params"])):
            if pa["type"] == "string" and pw["marshal"] == "LPWStr":
                if a["entry"] in ASSET_PATHS_CURRENT:
                    pre.append("std::wstring s%d = AssetPath(a%d);" % (i, i))
                    args.append("s%d.c_str()" % i)
                elif setter:
                    args.append("Kept(a%d)" % i)
                else:
                    pre.append("std::wstring s%d = Wide(a%d);" % (i, i))
                    args.append("a%d ? s%d.c_str() : nullptr" % (i, i))
            elif pa["type"] == "string" and a["entry"] in ASSET_PATHS_CURRENT:
                raise SystemExit("asset path with a narrow Windows string: " + a["entry"])
            elif pa["type"] == "string[]" and pw["marshal"] == "LPWStr":
                count = next((j for j in range(i + 1, len(a["params"])) if a["params"][j]["type"] == "uint"), None)
                if count is None:
                    raise SystemExit("string[] without a count parameter: " + a["entry"])
                pre.append("WideArray s%d(a%d, a%d);" % (i, i, count))
                args.append("s%d.get()" % i)
            else:
                args.append("a%d" % i)
        call = "reinterpret_cast<%s (*)(%s)>(g_targets[%d])(%s)" % (rtype(w, "w"), wsig or "void", idx, ", ".join(args))
        ret_a = "const char*" if kind == "os-getter" else rtype(a, "a")
        if kind == "os-getter":
            body = "return Returned(static_cast<const wchar_t*>(%s));" % call
        elif a["ret"] == "string" and w["retmarshal"] == "LPWStr":
            # the managed marshaler frees a returned string with CoTaskMemFree
            body = ("std::string r = Narrow(%s);\n    char* m = static_cast<char*>(CoTaskMemAlloc(r.size() + 1));\n"
                    "    if (m) memcpy(m, r.c_str(), r.size() + 1);\n    return m;" % call)
        elif a["ret"] == "void":
            body = call + ";"
        else:
            body = "return " + call + ";"
        cpp.append('extern "C" %s %s(%s)\n{\n    %s\n    %s\n}\n' % (ret_a, a["entry"], aparams or "void", " ".join(pre), body))

    names = ",\n".join('    "%s"' % t for t in targets)
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, "adapter.cpp"), "w", encoding="utf-8") as f:
        f.write(HEADER % {"lib": lib, "target": target, "n": len(targets), "names": names})
        f.write("".join(cpp))
    with open(os.path.join(out_dir, "thunks.asm"), "w", encoding="utf-8") as f:
        f.write("; Generated by tools/pinvoke_adapter.py. Do not edit.\nEXTERN g_targets:QWORD\n.code\n")
        f.write("".join(asm))
        f.write("END\n")
    with open(os.path.join(out_dir, "adapter.def"), "w", encoding="utf-8") as f:
        f.write("LIBRARY %s\nEXPORTS\n" % lib)
        f.write("".join("    %s\n" % e for e in exports))
    return exports


ASSET_PATHS_CURRENT = set()


def build(out_dir, lib, vsenv):
    """cl + ml64 + link through the MSVC environment (tools/vsenv.cmd)."""
    bat = os.path.join(out_dir, "build_adapter.cmd")
    with open(bat, "w") as f:
        f.write('@echo off\r\ncall "%s" >nul || exit /b 1\r\ncd /d "%s"\r\n' % (vsenv, out_dir))
        f.write("cl /nologo /c /O2 /MT /EHsc /std:c++17 adapter.cpp || exit /b 1\r\n")
        f.write("ml64 /nologo /c thunks.asm || exit /b 1\r\n")
        f.write("link /nologo /DLL /DEF:adapter.def /OUT:%s.dll adapter.obj thunks.obj kernel32.lib ole32.lib || exit /b 1\r\n" % lib)
    r = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True, errors="replace")
    if r.returncode:
        raise SystemExit("falha ao compilar o adaptador:\n" + (r.stdout + r.stderr)[-3000:])
    return os.path.join(out_dir, lib + ".dll")


def adapter(android_cs, windows_cs, lib, target, out_dir, vsenv, os_getters=(), asset_paths=(), platform_only=None,
            report=None, android_exports=None, windows_exports=None):
    """android_exports: what the game's Android library exports (only those are
    exported here); windows_exports: what the official Windows DLL exports (a
    pair whose Windows entry it lacks counts as missing)."""
    android, na = parse(android_cs)
    windows, nw = parse(windows_cs)
    if len(android) != na or len(windows) != nw:
        raise SystemExit("declarações não lidas: android %d/%d, windows %d/%d" % (len(android), na, len(windows), nw))
    ASSET_PATHS_CURRENT.clear()
    ASSET_PATHS_CURRENT.update(asset_paths)
    rows = classify(android, windows, set(os_getters), set(asset_paths))
    if android_exports is not None:
        rows = [r for r in rows if r[1]["entry"] in android_exports]
    if windows_exports is not None:
        rows = [("missing", a, None) if w is not None and w["entry"] not in windows_exports else (k, a, w)
                for k, a, w in rows]
    platform_only = platform_only or {}
    exports = generate(rows, lib, target, out_dir, platform_only)
    counts = {}
    for kind, a, w in rows:
        counts[kind] = counts.get(kind, 0) + 1
    left_out = [a["entry"] for kind, a, w in rows if kind == "missing" and a["entry"] not in exports]
    if report:
        with open(report, "w", encoding="utf-8") as f:
            for kind, a, w in rows:
                f.write("%-9s %s -> %s\n" % (kind, a["entry"], w["entry"] if w else "-"))
    dll = build(out_dir, lib, vsenv)
    return dll, counts, exports, left_out


if __name__ == "__main__":
    a_cs, w_cs, lib, target, out = sys.argv[1:6]
    vsenv = os.path.join(os.path.dirname(os.path.abspath(__file__)), "vsenv.cmd")
    print(adapter(a_cs, w_cs, lib, target, out, vsenv)[1:])
