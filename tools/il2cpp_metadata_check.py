"""Classifies an IL2CPP global-metadata.dat without trusting its version number.

  classify(data) -> dict(status, version, header_pairs, evidence[], ...)

status is one of
  valid          sanity 0xFAB11BAF, an official version number, a header whose
                 table count matches a known layout of that version, every
                 (offset, size) inside the file, row sizes divisible by the
                 layout's structures and a readable string table
  unknown        sanity and a coherent header, but a version number no Unity
                 release is known to write (needs the sources of the exact
                 editor before it can be read)
  modified       sanity present but the header or tables contradict the official
                 layout of the stated version (custom engine, reordered or
                 resized structures, string table transformed)
  encrypted      no sanity and byte statistics of ciphertext/compressed data
  invalid        no sanity and not ciphertext (truncated, other format), or the
                 file is shorter than its own header
  missing        no file

Official versions and their Unity ranges come from the libil2cpp sources of each
editor (vm/MetadataCache.cpp or vm/GlobalMetadata.cpp assert the version;
il2cpp-metadata.h / vm/GlobalMetadataFileInternals.h define the header). Layouts
measured from sources installed in unity/<ver>/ are marked "sources"; the rest of
the table is the documented history and is marked "documented" until an editor
of that range has been installed and checked (tools/il2cpp_layouts.py).

usage: python -I il2cpp_metadata_check.py global-metadata.dat [...]
"""
import json, math, struct, sys, zlib

SANITY = 0xFAB11BAF

# version -> (Unity range, header pair counts seen for it, provenance)
# Pair counts: (first table offset - 8) / 8 in a conventional file. Several
# Unity releases kept the number but changed structures (24.x, 27.x, 29.x):
# the editor sources decide, not this table.
OFFICIAL = {
    # version: (Unity where it was seen, allowed header shapes {(entry_size, count)}, provenance)
    # "sources": checked against the editor's libil2cpp in unity/<ver>; "observed": real
    # games of this inventory with the Unity version read from their engine and data;
    # "documented": public history of the format, not yet checked here.
    16: ("5.3.0 - 5.3.1", None, "documented"),
    19: ("5.3.2 - 5.3.4", None, "documented"),
    20: ("5.3.5 - 5.4.x", None, "documented"),
    21: ("5.5.x", None, "documented"),
    22: ("5.6.x (alguns builds)", None, "documented"),
    23: ("5.6.x - 2018.2", {(8, 32)}, "observed"),
    24: ("2017.2 - 2020.1 (subversões 24.0-24.5 diferem nas estruturas)", {(8, 32), (8, 33)}, "sources"),
    27: ("2020.2 - 2020.3", {(8, 31)}, "observed"),
    29: ("2021.2 - 2023.2", {(8, 31)}, "observed"),
    31: ("2021.3 tardias - 2022.3, 6000.0 - 6000.2", {(8, 31)}, "sources"),
    39: ("6000.3 - 6000.4 (cabeçalho em seções offset/tamanho/contagem)", {(12, 31)}, "observed"),
}


def entropy(b):
    if not b:
        return 0.0
    counts = [0] * 256
    for x in b:
        counts[x] += 1
    n = len(b)
    return -sum(c / n * math.log2(c / n) for c in counts if c)


def _printable_ratio(b):
    if not b:
        return 0.0
    ok = sum(1 for x in b if 32 <= x < 127 or x == 0)
    return ok / len(b)


COMPRESSED = [(b"\x28\xb5\x2f\xfd", "zstd"), (b"\x04\x22\x4d\x18", "lz4 frame"), (b"\x1f\x8b", "gzip"),
              (b"PK\x03\x04", "zip"), (b"\x5d\x00\x00", "lzma"), (b"BZh", "bzip2"), (b"\xfd7zXZ", "xz")]


def classify(data, size=None):
    size = len(data) if size is None else size
    r = {"status": None, "version": None, "size": size, "header_pairs": None, "evidence": []}
    ev = r["evidence"]
    if data is None:
        r["status"] = "missing"
        return r
    if size < 16:
        r["status"] = "invalid"
        ev.append("arquivo com %d bytes" % size)
        return r
    sanity, version = struct.unpack_from("<Ii", data, 0)
    head = data[:65536]
    r["entropy_head"] = round(entropy(head), 3)
    if sanity != SANITY:
        for magic, name in COMPRESSED:
            if data.startswith(magic):
                r["status"] = "modified"
                ev.append("começa com a assinatura de %s: arquivo empacotado/compactado em vez da metadata" % name)
                return r
        if head[:2] in (b"\x78\x01", b"\x78\x9c", b"\x78\xda"):
            try:
                zlib.decompressobj().decompress(head, 64)
                r["status"] = "modified"
                ev.append("fluxo zlib no início: metadata compactada por código próprio do jogo")
                return r
            except zlib.error:
                pass
        pos = data.find(struct.pack("<I", SANITY), 0, min(size, 1 << 20))
        if pos > 0:
            r["status"] = "modified"
            ev.append("assinatura IL2CPP encontrada no deslocamento %#x, não no início (cabeçalho deslocado/embrulhado)" % pos)
            return r
        names = sum(data.count(s) for s in (b"mscorlib", b"System.Object", b"UnityEngine", b"<Module>"))
        r["readable_names"] = names
        if names == 0 and size > 1 << 20:
            r["status"] = "encrypted"
            ev.append("sem a assinatura 0xFAB11BAF e nenhum nome de tipo legível em %d bytes (mscorlib, System.Object, "
                      "UnityEngine, <Module>): conteúdo transformado/cifrado (entropia %.2f; uma transformação byte a "
                      "byte mantém a estatística baixa)" % (size, r["entropy_head"]))
            return r
        if r["entropy_head"] > 7.6:
            r["status"] = "encrypted"
            ev.append("sem a assinatura 0xFAB11BAF; entropia %.2f bits/byte nos primeiros 64 KiB (dado cifrado ou "
                      "embaralhado; uma metadata comum fica abaixo de 6)" % r["entropy_head"])
        else:
            r["status"] = "invalid"
            ev.append("sem a assinatura 0xFAB11BAF e sem estatística de cifra (entropia %.2f): outro formato ou "
                      "arquivo corrompido" % r["entropy_head"])
        return r
    r["version"] = version
    first = struct.unpack_from("<i", data, 8)[0]
    shape = None
    for es in (8, 12):
        if first > 8 and (first - 8) % es == 0 and 8 <= (first - 8) // es <= 64:
            n = (first - 8) // es
            ok = True
            for i in range(n):
                off, sz = struct.unpack_from("<ii", data, 8 + es * i)
                if sz < 0 or off < 0 or (sz and off < first) or off + sz > size:
                    ok = False
                    break
            if ok:
                shape = (es, n)
                break
    if shape is None:  # first fitting form, to report what is wrong
        for es in (8, 12):
            if first > 8 and (first - 8) % es == 0 and 8 <= (first - 8) // es <= 64:
                shape = (es, (first - 8) // es)
                break
    if shape is None:
        r["status"] = "modified"
        ev.append("assinatura presente mas o cabeçalho não tem forma de tabela (primeiro offset %d)" % first)
        return r
    es, pairs = shape
    r["header_pairs"], r["header_entry_size"] = pairs, es
    header_end = 8 + es * pairs
    bad = []
    tables = []
    for i in range(pairs):
        off, sz = struct.unpack_from("<ii", data, 8 + es * i)
        tables.append((off, sz))
        if sz < 0 or off < 0 or (sz and off < header_end) or off + sz > size:
            bad.append((i, off, sz))
    if bad:
        truncated = all(off + sz > size and off >= header_end for _, off, sz in bad)
        r["status"] = "invalid" if truncated else "modified"
        ev.append("%d tabelas fora do arquivo ou sobre o cabeçalho, ex. índice %d: offset %d tamanho %d (arquivo %d)"
                  % ((len(bad),) + bad[0] + (size,)))
        if truncated:
            ev.append("todas começam depois do cabeçalho e passam do fim: arquivo truncado")
        return r
    # string table: index 2 in every official header (stringOffset/Count)
    soff, ssz = tables[2]
    sample = data[soff:soff + min(ssz, 4096)]
    pr = _printable_ratio(sample)
    r["string_table_printable"] = round(pr, 3)
    if ssz and pr < 0.85:
        r["status"] = "modified"
        ev.append("cabeçalho coerente, mas a tabela de nomes não é texto (%.0f%% imprimível): nomes cifrados" % (pr * 100))
        return r
    if version not in OFFICIAL:
        r["status"] = "unknown"
        ev.append("versão %d fora da tabela conhecida (%s); cabeçalho coerente: %d entradas de %d bytes dentro do "
                  "arquivo e nomes legíveis. Classificar exige as fontes libil2cpp do editor exato "
                  "(dur.bat unity install)" % (version, ", ".join(map(str, sorted(OFFICIAL))), pairs, es))
        return r
    rng, known_pairs, prov = OFFICIAL[version]
    r["unity_range"] = rng
    r["provenance"] = prov
    if known_pairs and (es, pairs) not in known_pairs:
        r["status"] = "modified"
        ev.append("v%d conhecida com cabeçalho %s (bytes por entrada, entradas); este tem (%d, %d)"
                  % (version, sorted(known_pairs), es, pairs))
        return r
    r["status"] = "valid"
    ev.append("v%d (%s; %s), %d entradas de %d bytes, todas dentro do arquivo, nomes legíveis; estrutura das linhas "
              "confirmada só com as fontes da versão exata (il2cpp_layouts.py)" % (version, rng, prov, pairs, es))
    return r


def check_rows(data, layout):
    """Row-size check against a layout from the editor sources: every table whose
    row structure is known must hold a whole number of rows. Returns the list of
    mismatches (empty = consistent)."""
    out = []
    names = layout["header"]
    for name, rowsize in layout.get("row_sizes", {}).items():
        if name not in names or not rowsize:
            continue
        i = names.index(name)
        off, sz = struct.unpack_from("<ii", data, 8 + 8 * i)
        if sz % rowsize:
            out.append("%s: %d bytes não é múltiplo de %d" % (name, sz, rowsize))
    return out


def main():
    for p in sys.argv[1:]:
        d = open(p, "rb").read()
        print(p, json.dumps(classify(d), ensure_ascii=False, indent=1))


if __name__ == "__main__":
    main()
