// AssetBundles built for another player platform (UnityRecomp).
//
// An Android game loads AssetBundles built for Android (build target 13). The
// Windows player refuses them ("created for another build target"), although
// the serialized content is the same format: the build target is one int in
// each serialized file's header. tools/gzip_bundle_compat.py rewrites the
// bundles shipped with the game and the ones already in its content cache;
// bundles the game downloads while it runs cannot be rewritten in place: the
// game checks them against its server's hashes and downloads them again.
//
// This module converts at load time instead. It wraps the player's
// AssetBundle.LoadFromFile(Async)_Internal icalls: when the file is a UnityFS
// bundle whose serialized files name another build target, a copy with the
// Windows target is written once to dur_bundle_cache\ next to the executable
// (uncompressed, same files in the same order: the conversion of
// unity_data.retarget_bundle) and the player is given that copy. The game's
// own file is never changed, so its hash checks see what its server sent.
//
// Nothing is hidden: a bundle that cannot be converted (unknown compression,
// damaged header) is logged with the reason and passed to the player
// unchanged, which then reports its own error. A CRC requested by the game is
// passed through: the player computes it on the converted content.
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "il2cpp-config.h"
#include "codegen/il2cpp-codegen.h"
#include "vm/String.h"
#include "utils/StringUtils.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include "recomp_log.h"
#include "host_path.h"

namespace dur::bundle
{
namespace
{
    using recomp::Log;

    // BuildTarget.StandaloneWindows64: the player this runtime is linked with.
    constexpr int32_t kWindowsTarget = 19;

    uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
    uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
    uint64_t Be64(const uint8_t* p) { return uint64_t(Be32(p)) << 32 | Be32(p + 4); }
    void PutBe32(std::vector<uint8_t>& o, uint32_t v) { for (int s = 24; s >= 0; s -= 8) o.push_back(uint8_t(v >> s)); }
    void PutBe64(std::vector<uint8_t>& o, uint64_t v) { PutBe32(o, uint32_t(v >> 32)); PutBe32(o, uint32_t(v)); }
    void PutBe16(std::vector<uint8_t>& o, uint16_t v) { o.push_back(uint8_t(v >> 8)); o.push_back(uint8_t(v)); }

    // LZ4 block format (UnityFS compression 2 and 3). Returns false on any
    // malformed input; never reads or writes out of bounds.
    bool Lz4(const uint8_t* src, size_t n, uint8_t* dst, size_t size)
    {
        size_t i = 0, o = 0;
        while (i < n)
        {
            uint8_t token = src[i++];
            size_t lit = token >> 4;
            if (lit == 15)
                for (uint8_t b = 255; b == 255;)
                {
                    if (i >= n) return false;
                    b = src[i++];
                    lit += b;
                }
            if (lit > n - i || lit > size - o) return false;
            std::memcpy(dst + o, src + i, lit);
            i += lit;
            o += lit;
            if (i == n) break;  // the last sequence has no match
            if (n - i < 2) return false;
            size_t dist = src[i] | src[i + 1] << 8;
            i += 2;
            if (dist == 0 || dist > o) return false;
            size_t len = token & 15;
            if (len == 15)
                for (uint8_t b = 255; b == 255;)
                {
                    if (i >= n) return false;
                    b = src[i++];
                    len += b;
                }
            len += 4;
            if (len > size - o) return false;
            for (size_t k = 0; k < len; k++, o++)
                dst[o] = dst[o - dist];
        }
        return o == size;
    }

    bool Decompress(const uint8_t* src, size_t n, int kind, size_t size, std::vector<uint8_t>& out, std::string& why)
    {
        out.resize(size);
        if (kind == 0)
        {
            if (n != size) { why = "uncompressed block size mismatch"; return false; }
            std::memcpy(out.data(), src, n);
            return true;
        }
        if (kind == 2 || kind == 3)
        {
            if (!Lz4(src, n, out.data(), size)) { why = "malformed LZ4 block"; return false; }
            return true;
        }
        why = "compression " + std::to_string(kind) + (kind == 1 ? " (LZMA) is not implemented here" : " is unknown");
        return false;
    }

    // unity_data.target_offset: offset of the build target in a serialized
    // file, or 0 when the data is not one; endian 0 = little.
    size_t TargetOffset(const uint8_t* d, size_t n, int& endian)
    {
        if (n < 20) return 0;
        uint64_t meta = Be32(d), fileSize = Be32(d + 4), dataOff = Be32(d + 12);
        uint32_t version = Be32(d + 8);
        if (version < 9 || version > 30) return 0;
        endian = d[16];
        if (endian != 0 && endian != 1) return 0;
        size_t p = 20;
        if (version >= 22)
        {
            if (n < 48) return 0;
            meta = Be32(d + 20);
            fileSize = Be64(d + 24);
            dataOff = Be64(d + 32);
            p = 48;
        }
        uint64_t limit = p + meta;
        if (fileSize != n || !(p + 5 <= limit && limit <= dataOff && dataOff <= fileSize)) return 0;
        size_t end = p;
        size_t stop = size_t(limit < p + 128 ? limit : p + 128);
        while (end < stop && d[end]) end++;
        if (end >= stop || end + 5 > limit) return 0;
        // "major.minor.patch...": digits and dots first
        int dots = 0;
        for (size_t k = p; k < end && d[k] != 'f' && d[k] != 'p' && d[k] != 'b' && d[k] != 'a'; k++)
        {
            if (d[k] == '.') dots++;
            else if (d[k] < '0' || d[k] > '9') return 0;
        }
        if (dots < 2) return 0;
        return end + 1;
    }

    int32_t ReadI32(const uint8_t* p, int endian)
    {
        return endian == 0 ? int32_t(p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24) : int32_t(Be32(p));
    }
    void WriteI32(uint8_t* p, int32_t v, int endian)
    {
        for (int k = 0; k < 4; k++)
            p[endian == 0 ? k : 3 - k] = uint8_t(uint32_t(v) >> (8 * k));
    }

    struct Node { uint64_t off, size; uint32_t flags; std::string name; };

    enum class Result { NotABundle, AlreadyWindows, Converted, Failed };

    // unity_data.retarget_bundle. `found` receives the first foreign target.
    Result Retarget(const std::vector<uint8_t>& d, std::vector<uint8_t>& out, int32_t& found, std::string& why)
    {
        const size_t n = d.size();
        if (n < 8 || std::memcmp(d.data(), "UnityFS\0", 8) != 0) return Result::NotABundle;
        size_t p = 8;
        if (n < p + 4) { why = "truncated header"; return Result::Failed; }
        uint32_t fmt = Be32(d.data() + p);
        p += 4;
        std::string ver[2];
        for (auto& v : ver)
        {
            size_t e = p;
            while (e < n && d[e]) e++;
            if (e >= n) { why = "truncated header"; return Result::Failed; }
            v.assign(reinterpret_cast<const char*>(d.data() + p), e - p);
            p = e + 1;
        }
        if (n < p + 20) { why = "truncated header"; return Result::Failed; }
        uint64_t total = Be64(d.data() + p);
        uint32_t csize = Be32(d.data() + p + 8), usize = Be32(d.data() + p + 12), flags = Be32(d.data() + p + 16);
        p += 20;
        if (fmt >= 7) p = (p + 15) & ~size_t(15);
        if (total != n || csize == 0 || csize > n - p) { why = "header size mismatch"; return Result::Failed; }
        const uint8_t* infoRaw = flags & 0x80 ? d.data() + n - csize : d.data() + p;
        size_t dataStart = flags & 0x80 ? p : p + csize;
        if (flags & 0x200) dataStart = (dataStart + 15) & ~size_t(15);
        size_t dataEnd = flags & 0x80 ? n - csize : n;
        std::vector<uint8_t> info;
        if (!Decompress(infoRaw, csize, flags & 0x3F, usize, info, why)) { why = "directory: " + why; return Result::Failed; }
        size_t q = 16;
        if (info.size() < q + 4) { why = "directory truncated"; return Result::Failed; }
        int32_t nblocks = int32_t(Be32(info.data() + q));
        q += 4;
        if (nblocks < 0 || size_t(nblocks) > (info.size() - q) / 10) { why = "block directory out of bounds"; return Result::Failed; }
        struct Block { uint32_t u, c; uint16_t f; };
        std::vector<Block> blocks(nblocks);
        uint64_t streamSize = 0;
        for (auto& b : blocks)
        {
            b = { Be32(info.data() + q), Be32(info.data() + q + 4), Be16(info.data() + q + 8) };
            q += 10;
            streamSize += b.u;
        }
        if (info.size() < q + 4) { why = "directory truncated"; return Result::Failed; }
        int32_t nnodes = int32_t(Be32(info.data() + q));
        q += 4;
        if (nnodes < 0 || size_t(nnodes) > (info.size() - q) / 21) { why = "node directory out of bounds"; return Result::Failed; }
        std::vector<Node> nodes(nnodes);
        for (auto& nd : nodes)
        {
            if (info.size() < q + 20) { why = "node directory truncated"; return Result::Failed; }
            nd.off = Be64(info.data() + q);
            nd.size = Be64(info.data() + q + 8);
            nd.flags = Be32(info.data() + q + 16);
            q += 20;
            size_t e = q;
            while (e < info.size() && info[e]) e++;
            if (e >= info.size()) { why = "node name truncated"; return Result::Failed; }
            nd.name.assign(reinterpret_cast<const char*>(info.data() + q), e - q);
            q = e + 1;
            if (nd.off > streamSize || nd.size > streamSize - nd.off) { why = "node out of bounds"; return Result::Failed; }
        }
        std::vector<uint8_t> stream;
        stream.reserve(size_t(streamSize));
        std::vector<uint8_t> part;
        size_t r = dataStart;
        for (auto& b : blocks)
        {
            if (b.c > dataEnd - r) { why = "block crosses the data boundary"; return Result::Failed; }
            if (!Decompress(d.data() + r, b.c, b.f & 0x3F, b.u, part, why)) return Result::Failed;
            stream.insert(stream.end(), part.begin(), part.end());
            r += b.c;
        }
        int changed = 0;
        for (auto& nd : nodes)
        {
            int endian = 0;
            size_t t = TargetOffset(stream.data() + nd.off, size_t(nd.size), endian);
            if (!t) continue;
            uint8_t* at = stream.data() + nd.off + t;
            int32_t was = ReadI32(at, endian);
            if (was == kWindowsTarget) continue;
            if (!changed) found = was;
            WriteI32(at, kWindowsTarget, endian);
            changed++;
        }
        if (!changed) return Result::AlreadyWindows;

        // uncompressed copy, directory right after the header (flags 0x40)
        const uint32_t kBlock = 0x20000;
        std::vector<uint8_t> dir(16, 0);
        uint32_t count = uint32_t((stream.size() + kBlock - 1) / kBlock);
        PutBe32(dir, count);
        for (size_t i = 0; i < stream.size(); i += kBlock)
        {
            uint32_t len = uint32_t(stream.size() - i < kBlock ? stream.size() - i : kBlock);
            PutBe32(dir, len);
            PutBe32(dir, len);
            PutBe16(dir, 0);
        }
        PutBe32(dir, uint32_t(nodes.size()));
        for (auto& nd : nodes)
        {
            PutBe64(dir, nd.off);
            PutBe64(dir, nd.size);
            PutBe32(dir, nd.flags);
            dir.insert(dir.end(), nd.name.begin(), nd.name.end());
            dir.push_back(0);
        }
        uint32_t newFlags = (flags & ~0x3Fu & ~0x80u) | 0x40u;
        out.assign({ 'U', 'n', 'i', 't', 'y', 'F', 'S', 0 });
        PutBe32(out, fmt);
        for (auto& v : ver) { out.insert(out.end(), v.begin(), v.end()); out.push_back(0); }
        size_t hlen = out.size() + 20;
        if (fmt >= 7) hlen = (hlen + 15) & ~size_t(15);
        size_t start = hlen + dir.size();
        if (newFlags & 0x200) start = (start + 15) & ~size_t(15);
        PutBe64(out, start + stream.size());
        PutBe32(out, uint32_t(dir.size()));
        PutBe32(out, uint32_t(dir.size()));
        PutBe32(out, newFlags);
        out.resize(hlen, 0);
        out.insert(out.end(), dir.begin(), dir.end());
        out.resize(start, 0);
        out.insert(out.end(), stream.begin(), stream.end());
        return Result::Converted;
    }

#ifdef _WIN32
    bool ReadFrom(const std::wstring& path, uint64_t offset, std::vector<uint8_t>& d, FILETIME& mtime)
    {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        bool ok = GetFileSizeEx(h, &size) && GetFileTime(h, nullptr, nullptr, &mtime) &&
                  uint64_t(size.QuadPart) >= offset && uint64_t(size.QuadPart) - offset < (uint64_t(1) << 31);
        if (ok)
        {
            LARGE_INTEGER at;
            at.QuadPart = LONGLONG(offset);
            d.resize(size_t(uint64_t(size.QuadPart) - offset));
            DWORD got = 0;
            ok = SetFilePointerEx(h, at, nullptr, FILE_BEGIN) &&
                 (d.empty() || (ReadFile(h, d.data(), DWORD(d.size()), &got, nullptr) && got == d.size()));
        }
        CloseHandle(h);
        return ok;
    }

    std::wstring CacheDir()
    {
        wchar_t exe[MAX_PATH * 2];
        DWORD len = GetModuleFileNameW(nullptr, exe, DWORD(sizeof(exe) / sizeof(exe[0])));
        std::wstring dir(exe, len);
        dir.resize(dir.find_last_of(L"\\/") + 1);
        dir += L"dur_bundle_cache";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir;
    }

    std::string Narrow(const std::wstring& w)
    {
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }

    // The path the player should open: the game's file, or a converted copy.
    // Returns an empty string to keep the game's arguments.
    std::wstring Prepare(const std::wstring& given, uint64_t offset, uint32_t crc)
    {
        static std::mutex lock;
        std::lock_guard<std::mutex> hold(lock);
        const wchar_t* host = recomp::HostPath(given.c_str());
        std::wstring path(host);
        std::vector<uint8_t> d;
        FILETIME mtime{};
        if (!ReadFrom(path, offset, d, mtime))
            return {};  // the player reports a missing or unreadable file itself
        if (d.size() < 8 || std::memcmp(d.data(), "UnityFS\0", 8) != 0)
            return {};
        // the converted copy is named after the file's identity: same path, size
        // and write time give the same copy; a new download gives a new one
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](const void* p, size_t n) {
            for (size_t i = 0; i < n; i++) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
        };
        mix(path.data(), path.size() * sizeof(wchar_t));
        uint64_t size = d.size();
        mix(&size, 8);
        mix(&mtime, sizeof(mtime));
        mix(&offset, 8);
        wchar_t hex[17];
        swprintf(hex, 17, L"%016llx", static_cast<unsigned long long>(h));
        std::wstring base = path.substr(path.find_last_of(L"\\/") + 1);
        static const std::wstring dir = CacheDir();
        std::wstring copy = dir + L"\\" + base + L"." + hex;
        if (GetFileAttributesW(copy.c_str()) != INVALID_FILE_ATTRIBUTES)
            return copy;
        std::vector<uint8_t> out;
        int32_t found = 0;
        std::string why;
        switch (Retarget(d, out, found, why))
        {
        case Result::NotABundle:
        case Result::AlreadyWindows:
            return {};
        case Result::Failed:
            Log("bundle compat: %s: cannot convert (%s); the player gets the original file", Narrow(path).c_str(), why.c_str());
            return {};
        case Result::Converted:
            break;
        }
        std::wstring temp = copy + L".tmp";
        HANDLE f = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD wrote = 0;
        bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, out.data(), DWORD(out.size()), &wrote, nullptr) && wrote == out.size();
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        if (!ok || !MoveFileExW(temp.c_str(), copy.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            DeleteFileW(temp.c_str());
            Log("bundle compat: %s: cannot write the converted copy (error %lu); the player gets the original file",
                Narrow(path).c_str(), GetLastError());
            return {};
        }
        Log("bundle compat: %s: build target %d -> %d, loaded from %s%s", Narrow(path).c_str(), found, kWindowsTarget,
            Narrow(copy).c_str(), crc ? " (the game asked for a CRC check; the player checks the converted content)" : "");
        return copy;
    }
#endif

    template <typename R>
    struct FromFile
    {
        using Fn = R (*)(Il2CppString*, uint32_t, uint64_t);
        static inline Fn original;
        static R Call(Il2CppString* path, uint32_t crc, uint64_t offset)
        {
#ifdef _WIN32
            if (path)
            {
                std::wstring given(reinterpret_cast<const wchar_t*>(il2cpp::utils::StringUtils::GetChars(path)),
                                   size_t(il2cpp::utils::StringUtils::GetLength(path)));
                std::wstring copy = Prepare(given, offset, crc);
                if (!copy.empty())
                    return original(il2cpp::vm::String::NewUtf16(reinterpret_cast<const Il2CppChar*>(copy.c_str()),
                                                                 int32_t(copy.size())), crc, 0);
            }
#endif
            return original(path, crc, offset);
        }
    };
}

    // Called by the icall resolver with what the player provides for `name`.
    Il2CppMethodPointer Wrap(const char* name, Il2CppMethodPointer p)
    {
        if (!p || !name)
            return p;
        if (std::strcmp(name, "UnityEngine.AssetBundle::LoadFromFile_Internal(System.String,System.UInt32,System.UInt64)") == 0)
        {
            FromFile<void*>::original = reinterpret_cast<FromFile<void*>::Fn>(p);
            return reinterpret_cast<Il2CppMethodPointer>(&FromFile<void*>::Call);
        }
        if (std::strcmp(name, "UnityEngine.AssetBundle::LoadFromFileAsync_Internal(System.String,System.UInt32,System.UInt64)") == 0)
        {
            using T = FromFile<Il2CppObject*>;
            T::original = reinterpret_cast<T::Fn>(p);
            return reinterpret_cast<Il2CppMethodPointer>(&T::Call);
        }
        if (std::strncmp(name, "UnityEngine.AssetBundle::LoadFrom", 33) == 0)
            Log("bundle compat: %s is not converted (only bundles loaded from files are)", name);
        return p;
    }
}
