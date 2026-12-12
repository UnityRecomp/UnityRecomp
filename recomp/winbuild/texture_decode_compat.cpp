// ETC / EAC texture decoding for the Windows player (UnityRecomp).
//
// Android builds ship textures as ETC1, ETC2 and EAC. The Windows player of
// the same Unity version reports "RGBA Compressed ETC2 UNorm format is not
// supported, decompressing texture" and calls DecompressNativeTextureFormat to
// get RGBA32, but that function only carries the desktop decoders (DXT1/DXT5,
// BC4-BC7): for any other format it returns false without writing anything,
// and the player uploads the zero-filled buffer. Measured in Free Fire: the
// four Spine atlases of the login screen (ETC2_RGBA8) reached glTexSubImage2D
// with 0 non-zero texels while the same textures decode correctly from the
// bundle.
//
// Here DecompressNativeTextureFormat is located in UnityPlayer.dll by its code
// and detoured: ETC1 (34), EAC R/RG (41-44) and ETC2 RGB/RGBA1/RGBA8 (45-47)
// are decoded to RGBA32 by the decoder below (written from the Khronos ETC2/EAC
// specification); every other format goes to the player's own code unchanged.
// If the function cannot be located the reason is logged and nothing is
// patched. DUR_ETC_DECODE=0 turns the detour off (diagnosis).
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <algorithm>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "recomp_log.h"

namespace
{
    // ------------------------------------------------------------------ decoder

    inline uint8_t Clamp255(int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }
    inline int Ext4(int v) { return (v << 4) | v; }
    inline int Ext5(int v) { return (v << 3) | (v >> 2); }
    inline int Ext6(int v) { return (v << 2) | (v >> 4); }
    inline int Ext7(int v) { return (v << 1) | (v >> 6); }

    inline uint64_t BigEndian64(const uint8_t* p)
    {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i)
            v = (v << 8) | p[i];
        return v;
    }
    inline int Bits(uint64_t v, int hi, int count) { return int((v >> (hi - count + 1)) & ((1ull << count) - 1)); }

    const int kEtcModifiers[8][2] = {{2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}};
    const int kEtcDistances[8] = {3, 6, 11, 16, 23, 32, 41, 64};
    const int kEacModifiers[16][8] = {
        {-3, -6, -9, -15, 2, 5, 8, 14}, {-3, -7, -10, -13, 2, 6, 9, 12}, {-2, -5, -8, -13, 1, 4, 7, 12},
        {-2, -4, -6, -13, 1, 3, 5, 12}, {-3, -6, -8, -12, 2, 5, 7, 11}, {-3, -7, -9, -11, 2, 6, 8, 10},
        {-4, -7, -8, -11, 3, 6, 7, 10}, {-3, -5, -8, -11, 2, 4, 7, 10}, {-2, -6, -8, -10, 1, 5, 7, 9},
        {-2, -5, -8, -10, 1, 4, 7, 9},  {-2, -4, -8, -10, 1, 3, 7, 9},  {-2, -5, -7, -10, 1, 4, 6, 9},
        {-3, -4, -7, -10, 2, 3, 6, 9},  {-1, -2, -3, -10, 0, 1, 2, 9},  {-4, -6, -8, -9, 3, 5, 7, 8},
        {-3, -5, -7, -9, 2, 4, 6, 8}};

    // out: 16 texels, RGBA bytes, texel (x, y) at out[(y * 4 + x) * 4]
    // etc1: ETC1 rules only (no T/H/planar); punch: ETC2 punch-through alpha
    void DecodeEtcColor(const uint8_t* block, uint8_t* out, bool etc1, bool punch)
    {
        const uint64_t b = BigEndian64(block);
        const bool diff = (b >> 33) & 1;   // "opaque" bit for punch-through
        const bool flip = (b >> 32) & 1;
        const uint32_t idx = uint32_t(b);
        auto PixelIndex = [&](int x, int y) {
            int i = x * 4 + y;
            return int(((idx >> (16 + i)) & 1) << 1 | ((idx >> i) & 1));
        };
        auto Put = [&](int x, int y, int r, int g, int bl, int a) {
            uint8_t* p = out + (y * 4 + x) * 4;
            p[0] = Clamp255(r); p[1] = Clamp255(g); p[2] = Clamp255(bl); p[3] = uint8_t(a);
        };
        const bool transparentPossible = punch && !diff;

        int base[2][3];
        bool individual = !punch && !diff;
        if (individual)
        {
            base[0][0] = Ext4(Bits(b, 63, 4)); base[1][0] = Ext4(Bits(b, 59, 4));
            base[0][1] = Ext4(Bits(b, 55, 4)); base[1][1] = Ext4(Bits(b, 51, 4));
            base[0][2] = Ext4(Bits(b, 47, 4)); base[1][2] = Ext4(Bits(b, 43, 4));
        }
        else
        {
            int r = Bits(b, 63, 5), g = Bits(b, 55, 5), bl = Bits(b, 47, 5);
            int dr = Bits(b, 58, 3), dg = Bits(b, 50, 3), db = Bits(b, 42, 3);
            dr = dr >= 4 ? dr - 8 : dr; dg = dg >= 4 ? dg - 8 : dg; db = db >= 4 ? db - 8 : db;
            int r2 = r + dr, g2 = g + dg, b2 = bl + db;
            if (!etc1 && (r2 < 0 || r2 > 31))
            {
                // T mode
                int c1[3] = {Ext4((Bits(b, 60, 2) << 2) | Bits(b, 57, 2)), Ext4(Bits(b, 55, 4)), Ext4(Bits(b, 51, 4))};
                int c2[3] = {Ext4(Bits(b, 47, 4)), Ext4(Bits(b, 43, 4)), Ext4(Bits(b, 39, 4))};
                int d = kEtcDistances[(Bits(b, 35, 2) << 1) | Bits(b, 32, 1)];
                int paint[4][3];
                for (int c = 0; c < 3; ++c)
                {
                    paint[0][c] = c1[c]; paint[1][c] = c2[c] + d; paint[2][c] = c2[c]; paint[3][c] = c2[c] - d;
                }
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x)
                    {
                        int i = PixelIndex(x, y);
                        if (transparentPossible && i == 2) Put(x, y, 0, 0, 0, 0);
                        else Put(x, y, paint[i][0], paint[i][1], paint[i][2], 255);
                    }
                return;
            }
            if (!etc1 && (g2 < 0 || g2 > 31))
            {
                // H mode
                int r1 = Bits(b, 62, 4), g1 = (Bits(b, 58, 3) << 1) | Bits(b, 52, 1), b1 = (Bits(b, 51, 1) << 3) | Bits(b, 49, 3);
                int rr2 = Bits(b, 46, 4), gg2 = Bits(b, 42, 4), bb2 = Bits(b, 38, 4);
                int order = ((r1 << 8) | (g1 << 4) | b1) >= ((rr2 << 8) | (gg2 << 4) | bb2) ? 1 : 0;
                int d = kEtcDistances[(Bits(b, 34, 1) << 2) | (Bits(b, 32, 1) << 1) | order];
                int c1[3] = {Ext4(r1), Ext4(g1), Ext4(b1)}, c2[3] = {Ext4(rr2), Ext4(gg2), Ext4(bb2)};
                int paint[4][3];
                for (int c = 0; c < 3; ++c)
                {
                    paint[0][c] = c1[c] + d; paint[1][c] = c1[c] - d; paint[2][c] = c2[c] + d; paint[3][c] = c2[c] - d;
                }
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x)
                    {
                        int i = PixelIndex(x, y);
                        if (transparentPossible && i == 2) Put(x, y, 0, 0, 0, 0);
                        else Put(x, y, paint[i][0], paint[i][1], paint[i][2], 255);
                    }
                return;
            }
            if (!etc1 && (b2 < 0 || b2 > 31))
            {
                // planar mode (always opaque)
                int ro = Ext6(Bits(b, 62, 6));
                int go = Ext7((Bits(b, 56, 1) << 6) | Bits(b, 54, 6));
                int bo = Ext6((Bits(b, 48, 1) << 5) | (Bits(b, 44, 2) << 3) | Bits(b, 41, 3));
                int rh = Ext6((Bits(b, 38, 5) << 1) | Bits(b, 32, 1));
                int gh = Ext7(Bits(b, 31, 7)), bh = Ext6(Bits(b, 24, 6));
                int rv = Ext6(Bits(b, 18, 6)), gv = Ext7(Bits(b, 12, 7)), bv = Ext6(Bits(b, 5, 6));
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x)
                        Put(x, y, (x * (rh - ro) + y * (rv - ro) + 4 * ro + 2) >> 2,
                            (x * (gh - go) + y * (gv - go) + 4 * go + 2) >> 2,
                            (x * (bh - bo) + y * (bv - bo) + 4 * bo + 2) >> 2, 255);
                return;
            }
            base[0][0] = Ext5(r); base[0][1] = Ext5(g); base[0][2] = Ext5(bl);
            base[1][0] = Ext5(r2 & 31); base[1][1] = Ext5(g2 & 31); base[1][2] = Ext5(b2 & 31);
        }

        const int table[2] = {Bits(b, 39, 3), Bits(b, 36, 3)};
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
            {
                int sub = flip ? (y >= 2) : (x >= 2);
                int i = PixelIndex(x, y);
                if (transparentPossible && i == 2)
                {
                    Put(x, y, 0, 0, 0, 0);
                    continue;
                }
                const int* m = kEtcModifiers[table[sub]];
                int mod = i == 0 ? m[0] : i == 1 ? m[1] : i == 2 ? -m[0] : -m[1];
                if (transparentPossible && i == 0) mod = 0;   // punch-through, non-opaque: index 0 is the base color
                Put(x, y, base[sub][0] + mod, base[sub][1] + mod, base[sub][2] + mod, 255);
            }
    }

    // EAC: 8-bit alpha (ETC2_RGBA8) or 11-bit R/G channels reduced to 8 bits.
    // out: 16 bytes, texel (x, y) at out[(y * 4 + x) * stride]
    void DecodeEac(const uint8_t* block, uint8_t* out, int stride, bool elevenBit, bool isSigned)
    {
        const uint64_t b = BigEndian64(block);
        const int baseRaw = int(block[0]);
        const int mult = block[1] >> 4;
        const int* m = kEacModifiers[block[1] & 15];
        for (int x = 0; x < 4; ++x)
            for (int y = 0; y < 4; ++y)
            {
                int i = x * 4 + y;
                int sel = int((b >> (45 - 3 * i)) & 7);
                int v;
                if (!elevenBit)
                    v = Clamp255(baseRaw + m[sel] * mult);
                else if (!isSigned)
                {
                    int w = baseRaw * 8 + 4 + (mult ? m[sel] * mult * 8 : m[sel]);
                    w = w < 0 ? 0 : w > 2047 ? 2047 : w;
                    v = w >> 3;
                }
                else
                {
                    int sb = int(int8_t(block[0]));
                    if (sb == -128) sb = -127;
                    int w = sb * 8 + (mult ? m[sel] * mult * 8 : m[sel]);
                    w = w < -1023 ? -1023 : w > 1023 ? 1023 : w;
                    v = ((w + 1023) * 255 + 1023) / 2046;
                }
                out[(y * 4 + x) * stride] = uint8_t(v);
            }
    }

    bool IsHandled(int fmt) { return fmt == 34 || (fmt >= 41 && fmt <= 47); }

    // Same contract as the player's decoders: blocks of 4x4 written to dst with
    // a row stride of dstWidth texels; texels past dstWidth/dstHeight are dropped.
    void DecodeImage(int fmt, int width, int height, const uint8_t* src, int dstWidth, int dstHeight, uint8_t* dst)
    {
        if (width <= 0 || height <= 0 || dstWidth <= 0 || dstHeight <= 0) return;
        const int bx = (width - 1) / 4 + 1, by = (height - 1) / 4 + 1;
        const int blocksX = std::min(bx, (dstWidth - 1) / 4 + 1);
        const int blocksY = std::min(by, (dstHeight - 1) / 4 + 1);
        const int blockBytes = (fmt == 47 || fmt == 43 || fmt == 44) ? 16 : 8;
        uint8_t texels[64];
        for (int yb = 0; yb < blocksY; ++yb)
            for (int xb = 0; xb < blocksX; ++xb)
            {
                const uint8_t* blk = src + (size_t(yb) * bx + xb) * blockBytes;
                switch (fmt)
                {
                case 34: DecodeEtcColor(blk, texels, true, false); break;
                case 45: DecodeEtcColor(blk, texels, false, false); break;
                case 46: DecodeEtcColor(blk, texels, false, true); break;
                case 47:
                    DecodeEtcColor(blk + 8, texels, false, false);
                    DecodeEac(blk, texels + 3, 4, false, false);
                    break;
                default:   // EAC R11 / RG11
                {
                    const bool sgn = fmt == 42 || fmt == 44;
                    for (int t = 0; t < 16; ++t) { texels[t * 4 + 1] = 0; texels[t * 4 + 2] = 0; texels[t * 4 + 3] = 255; }
                    DecodeEac(blk, texels, 4, true, sgn);
                    if (fmt == 43 || fmt == 44) DecodeEac(blk + 8, texels + 1, 4, true, sgn);
                    break;
                }
                }
                const int blockX = xb * 4, blockY = yb * 4;
                const int rows = std::min(4, dstHeight - blockY);
                const size_t rowBytes = size_t(std::min(4, dstWidth - blockX)) * 4;
                auto output = dst + (size_t(blockY) * dstWidth + blockX) * 4;
                for (int y = 0; y < rows; ++y)
                    memcpy(output + size_t(y) * dstWidth * 4, texels + y * 16, rowBytes);
            }
    }

    // ------------------------------------------------------------------ detour

    // bool DecompressNativeTextureFormat(TextureFormat srcFormat, TextureFormat dstFormat,
    //     int width, int height, const UInt32* src, int dstWidth, int dstHeight, UInt32* dst)
    using DecompressFn = bool (*)(int, int, int, int, const uint32_t*, int, int, uint32_t*);
    DecompressFn g_original = nullptr;
    std::atomic<uint64_t> g_loggedFormats{0};

    bool HookedDecompress(int srcFormat, int dstFormat, int width, int height, const uint32_t* src,
                          int dstWidth, int dstHeight, uint32_t* dst)
    {
        // GetDecompressTextureFormat asks for RGBA32 (4) for every format but BC6H
        if (IsHandled(srcFormat) && dstFormat == 4 && src && dst)
        {
            uint64_t bit = 1ull << srcFormat;
            if (!(g_loggedFormats.fetch_or(bit) & bit))
                recomp::Log("texture decode: decoding TextureFormat %d to RGBA32 on the CPU (first %dx%d)", srcFormat, width, height);
            DecodeImage(srcFormat, width, height, reinterpret_cast<const uint8_t*>(src), dstWidth, dstHeight,
                        reinterpret_cast<uint8_t*>(dst));
            return true;
        }
        return g_original(srcFormat, dstFormat, width, height, src, dstWidth, dstHeight, dst);
    }

    // Unity 2018.4 Win64 player: prologue (15 bytes, no RIP-relative operand)
    // followed by the block math and the format switch (srcFormat - 10, 18 cases).
    const uint8_t kSignature[] = {
        0x40, 0x55, 0x53, 0x48, 0x8d, 0x6c, 0x24, 0xd1, 0x48, 0x81, 0xec, 0x88, 0x00, 0x00, 0x00,
        0x44, 0x8b, 0xda, 0x41, 0x8d, 0x40, 0x03, 0x99, 0x83, 0xc1, 0xf6, 0x83, 0xe2, 0x03, 0x8d,
        0x1c, 0x02, 0xc1, 0xfb, 0x02, 0x41, 0x8d, 0x41, 0x03, 0x99, 0x89, 0x5d, 0x5f, 0x83, 0xe2,
        0x03, 0x03, 0xc2, 0xc1, 0xf8, 0x02, 0x44, 0x8b, 0xd0, 0x83, 0xf9, 0x11, 0x0f};
    const size_t kPrologue = 15;

    uint8_t* FindInText(HMODULE module)
    {
        auto base = reinterpret_cast<uint8_t*>(module);
        auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        auto sec = IMAGE_FIRST_SECTION(nt);
        uint8_t* found = nullptr;
        int hits = 0;
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
        {
            if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            uint8_t* p = base + sec->VirtualAddress;
            size_t n = sec->Misc.VirtualSize;
            for (size_t o = 0; o + sizeof kSignature <= n; ++o)
                if (p[o] == kSignature[0] && memcmp(p + o, kSignature, sizeof kSignature) == 0)
                {
                    found = p + o;
                    ++hits;
                }
        }
        return hits == 1 ? found : nullptr;
    }

    void Install()
    {
        const char* env = getenv("DUR_ETC_DECODE");
        if (env && env[0] == '0')
        {
            recomp::Log("texture decode: DUR_ETC_DECODE=0, ETC/EAC textures keep the player's behaviour (empty)");
            return;
        }
        HMODULE player = GetModuleHandleW(L"UnityPlayer.dll");
        if (!player)
        {
            recomp::Log("texture decode: UnityPlayer.dll is not loaded; ETC/EAC decoding not installed");
            return;
        }
        uint8_t* target = FindInText(player);
        if (!target)
        {
            recomp::Log("texture decode: DecompressNativeTextureFormat not found in UnityPlayer.dll (unknown player build); "
                        "ETC/EAC textures this player cannot sample will stay empty");
            return;
        }
        // trampoline: the original prologue, then an absolute jump back past it
        auto tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!tramp)
        {
            recomp::Log("texture decode: VirtualAlloc failed (%lu); ETC/EAC decoding not installed", GetLastError());
            return;
        }
        memcpy(tramp, target, kPrologue);
        uint8_t* j = tramp + kPrologue;
        j[0] = 0xff; j[1] = 0x25; memset(j + 2, 0, 4);   // jmp [rip+0]
        uint64_t back = reinterpret_cast<uint64_t>(target + kPrologue);
        memcpy(j + 6, &back, 8);
        FlushInstructionCache(GetCurrentProcess(), tramp, 64);
        g_original = reinterpret_cast<DecompressFn>(tramp);

        DWORD old = 0;
        if (!VirtualProtect(target, kPrologue, PAGE_EXECUTE_READWRITE, &old))
        {
            recomp::Log("texture decode: VirtualProtect failed (%lu); ETC/EAC decoding not installed", GetLastError());
            return;
        }
        uint8_t patch[kPrologue];
        patch[0] = 0x48; patch[1] = 0xb8;                 // mov rax, imm64
        uint64_t hook = reinterpret_cast<uint64_t>(&HookedDecompress);
        memcpy(patch + 2, &hook, 8);
        patch[10] = 0xff; patch[11] = 0xe0;               // jmp rax
        patch[12] = patch[13] = patch[14] = 0x90;
        memcpy(target, patch, kPrologue);
        VirtualProtect(target, kPrologue, old, &old);
        FlushInstructionCache(GetCurrentProcess(), target, kPrologue);
        recomp::Log("texture decode: DecompressNativeTextureFormat at UnityPlayer+0x%llx detoured; "
                    "ETC1/ETC2/EAC now decode to RGBA32",
                    static_cast<unsigned long long>(target - reinterpret_cast<uint8_t*>(player)));
    }

    // GameAssembly.dll is loaded by UnityPlayer.dll, before any texture exists
    struct Installer { Installer() { Install(); } } g_installer;
}
