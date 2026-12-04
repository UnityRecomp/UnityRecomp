"""Resolve an explicit set of AArch64 ELF modules without loading guest code."""

import argparse
from collections import deque
from dataclasses import asdict, dataclass
import hashlib
import json
from pathlib import Path

from elftools.elf.elffile import ELFFile

TLS_RELOCS = {1028: "DTPMOD64", 1029: "DTPREL64", 1030: "TPREL64", 1031: "TLSDESC"}


@dataclass(frozen=True)
class Symbol:
    name: str
    version: str | None
    provider: str | None
    kind: str
    value: int
    size: int
    weak: bool
    default: bool
    index: int
    absolute: bool


class Module:
    def __init__(self, path):
        self.path = Path(path)
        with self.path.open("rb") as stream:
            self.sha256 = hashlib.file_digest(stream, "sha256").digest()
            stream.seek(0)
            elf = ELFFile(stream)
            if elf.elfclass != 64 or not elf.little_endian or elf["e_machine"] != "EM_AARCH64":
                raise ValueError(f"Expected little-endian AArch64 ELF: {path}")
            dynamic = elf.get_section_by_name(".dynamic")
            dynsym = elf.get_section_by_name(".dynsym")
            if dynamic is None or dynsym is None or elf["e_type"] != "ET_DYN":
                raise ValueError(f"Expected a shared object with dynamic sections: {path}")
            self.needed = tuple(t.needed for t in dynamic.iter_tags("DT_NEEDED"))
            self.soname = next((t.soname for t in dynamic.iter_tags("DT_SONAME")), self.path.name)
            self.pie = any(t["d_val"] & 0x08000000 for t in dynamic.iter_tags("DT_FLAGS_1"))
            definitions, requirements = {}, {}
            verdef = elf.get_section_by_name(".gnu.version_d")
            if verdef is not None:
                for entry, auxiliary in verdef.iter_versions():
                    definitions[entry["vd_ndx"]] = next(auxiliary).name
            verneed = elf.get_section_by_name(".gnu.version_r")
            if verneed is not None:
                for entry, auxiliary in verneed.iter_versions():
                    for version in auxiliary:
                        requirements[version["vna_other"] & 0x7fff] = (entry.name, version.name)
            versym = elf.get_section_by_name(".gnu.version")
            exports = {}
            symbols = []
            imports = []
            for i, symbol in enumerate(dynsym.iter_symbols()):
                defined = symbol["st_shndx"] != "SHN_UNDEF"
                raw = versym.get_symbol(i)["ndx"] if versym is not None else None
                hidden = bool(raw & 0x8000) if isinstance(raw, int) else False
                index = raw & 0x7fff if isinstance(raw, int) else 0
                provider = version = None
                if index > 1:
                    if defined:
                        version = definitions[index]
                    else:
                        provider, version = requirements[index]
                info = symbol["st_info"]
                entry = Symbol(symbol.name, version, provider, info["type"], symbol["st_value"],
                               symbol["st_size"], info["bind"] == "STB_WEAK", not hidden,
                               i, symbol["st_shndx"] == "SHN_ABS")
                symbols.append(entry)
                if not symbol.name or info["bind"] not in ("STB_GLOBAL", "STB_WEAK"):
                    continue
                visibility = symbol["st_other"]["visibility"]
                if defined and visibility in ("STV_DEFAULT", "STV_PROTECTED"):
                    exports.setdefault(entry.name, []).append(entry)
                if not defined:
                    imports.append(entry)
            self.exports = exports
            self.imports = imports
            tls = [segment for segment in elf.iter_segments() if segment["p_type"] == "PT_TLS"]
            self.tls = None
            if tls:
                if len(tls) != 1:
                    raise ValueError(f"Multiple TLS templates in {path}")
                seg = tls[0]
                align = seg["p_align"] or 1
                size, filesz = seg["p_memsz"], seg["p_filesz"]
                if align & (align - 1) or filesz > size or seg["p_offset"] + filesz > elf.stream_len:
                    raise ValueError(f"Invalid TLS template in {path}")
                self.tls = dict(alignment=align, size=size, template=seg.data().hex())
                for entry in (e for group in exports.values() for e in group):
                    if entry.kind == "STT_TLS":
                        if entry.value + entry.size > size:
                            raise ValueError(f"TLS export outside template: {entry.name}")
            self.tls_relocs = []
            for section in elf.iter_sections():
                if section["sh_type"] != "SHT_RELA" or elf.get_section(section["sh_link"]).name != ".dynsym":
                    continue
                for relocation in section.iter_relocations():
                    kind = TLS_RELOCS.get(relocation["r_info_type"])
                    if kind:
                        definition = symbols[relocation["r_info_sym"]]
                        self.tls_relocs.append(dict(offset=relocation["r_offset"], model=kind,
                                                    symbol=definition.name, version=definition.version,
                                                    symbol_index=definition.index,
                                                    defined=relocation["r_info_sym"] != 0 and
                                                    dynsym.get_symbol(relocation["r_info_sym"])["st_shndx"] != "SHN_UNDEF",
                                                    value=definition.value, addend=relocation["r_addend"]))


def build_plan(root, dependencies, aliases=None):
    modules = {}
    for module in (root, *dependencies):
        if module.soname in modules:
            raise ValueError(f"Duplicate SONAME {module.soname}")
        modules[module.soname] = module
    aliases = aliases or {}
    for requested, soname in aliases.items():
        if requested in modules or soname not in modules:
            raise ValueError(f"Invalid explicit dependency alias {requested}={soname}")
    scope = []
    missing = []
    queue = deque([root.soname])
    visited = set()
    while queue:
        name = queue.popleft()
        name = aliases.get(name, name)
        if name in visited:
            continue
        visited.add(name)
        if name not in modules:
            missing.append(name)
            continue
        module = modules[name]
        scope.append(module)
        queue.extend(module.needed)
    bindings = []
    for consumer in scope:
        for required in consumer.imports:
            match = None
            for provider in scope:
                if required.provider is not None and provider.soname != aliases.get(required.provider, required.provider):
                    continue
                for item in provider.exports.get(required.name, ()):
                    if (required.version is not None and item.version != required.version or
                            required.version is None and not item.default):
                        continue
                    if required.kind != "STT_NOTYPE" and item.kind != required.kind:
                        continue
                    match = dict(module=provider.soname, value=item.value, kind=item.kind,
                                 size=item.size, absolute=item.absolute)
                    break
                if match:
                    break
            bindings.append(dict(consumer=consumer.soname, required=asdict(required), binding=match))
    tls_modules = {m.soname: index for index, m in enumerate((m for m in scope if m.tls), start=1)}
    lookup = {(b["consumer"], b["required"]["index"]): b["binding"]
              for b in bindings}
    tls = {}
    for module in scope:
        if not module.tls and not module.tls_relocs:
            continue
        relocations = []
        for rel in module.tls_relocs:
            provider, value = module.soname, rel["value"]
            if rel["symbol"] and not rel["defined"]:
                binding = lookup.get((module.soname, rel["symbol_index"]))
                provider, value = (binding["module"], binding["value"]) if binding else (None, None)
            module_id = tls_modules.get(provider)
            offset = None
            if module_id is not None:
                offset = 0 if rel["model"] == "DTPMOD64" else value + rel["addend"]
            if offset is not None and not 0 <= offset <= modules[provider].tls["size"]:
                raise ValueError(f"TLS relocation addresses outside {provider}: {rel['symbol']}")
            relocations.append(dict(rel, provider=provider, module_id=module_id, module_offset=offset))
        tls[module.soname] = dict(module_id=tls_modules.get(module.soname), template=module.tls,
                                  relocations=relocations)
    return dict(scope=[m.soname for m in scope], aliases=aliases, missing=missing, bindings=bindings, tls=tls,
                dependencies_resolved=not missing and all(b["binding"] or b["required"]["weak"] for b in bindings)
                and all(rel["module_id"] is not None for m in tls.values() for rel in m["relocations"]))


def write_runtime_plan(path, plan, modules, *, local_exec_offset=0, factory="MakeElfPlan"):
    """Compile a resolved explicit plan into the optional Windows runtime configuration."""
    if not plan["dependencies_resolved"]:
        raise ValueError("Cannot publish a plan with unresolved required dependencies")
    order = {name: index for index, name in enumerate(plan["scope"], 1)}
    libraries = {module.soname: module for module in modules}
    if local_exec_offset and not libraries[plan["scope"][0]].pie:
        raise ValueError("Local-exec TLS requires a PIE root")
    lines = ['#pragma once', '#include "elf_planned_link.h"',
             f'inline std::vector<recomp::ElfModulePlan> {factory}()', '{', '    return {']
    for name in order:
        module = libraries[name]
        needed = ', '.join(json.dumps(dep, ensure_ascii=False) for dep in module.needed)
        digest = ', '.join(str(byte) for byte in module.sha256)
        lines.append(f'        {{L{json.dumps(module.path.resolve().as_posix(), ensure_ascii=False)}, '
                     f'{{{digest}}}, {{{needed}}}, {{')
        for item in plan["bindings"]:
            if item["consumer"] != name or item["required"]["kind"] == "STT_TLS":
                continue
            required, binding = item["required"], item["binding"]
            provider = order[binding["module"]] if binding else 0
            address = binding["value"] if binding else 0
            size = binding["size"] if binding else 0
            absolute = bool(binding and binding["absolute"])
            q = json.dumps(required["name"], ensure_ascii=False)
            lines.append(f'            {{{required["index"]}, {q}, {provider}, {address}, {size}, '
                         f'{str(absolute).lower()}}},')
        lines.append('        }, {')
        for rel in plan["tls"].get(name, {}).get("relocations", []):
            kind = next(number for number, name in TLS_RELOCS.items() if name == rel["model"])
            lines.append(f'            {{{rel["offset"]}, {rel["symbol_index"]}, {rel["addend"]}, '
                         f'{order[rel["provider"]]}, {rel["module_offset"]}, {kind}}},')
        tls = module.tls or dict(alignment=0, size=0, template="")
        template = ', '.join(str(byte) for byte in bytes.fromhex(tls["template"]))
        dependencies = ', '.join(str(order[plan["aliases"].get(dep, dep)]) for dep in module.needed)
        lines.append(f'        }}, {{{template}}}, {tls["size"]}, {tls["alignment"]}, {{{dependencies}}}, {{')
        for kind in ("STT_FUNC", "STT_OBJECT"):
            for group in module.exports.values():
                for export in group:
                    if export.kind == kind and not export.absolute:
                        symbol = json.dumps(export.name, ensure_ascii=False)
                        version = json.dumps(export.version or "", ensure_ascii=False)
                        lines.append(f'            {{{symbol}, {version}, {export.value}, {str(export.default).lower()}}},')
            if kind == "STT_FUNC":
                lines.append('        }, {')
        offset = local_exec_offset if name == plan["scope"][0] else 0
        lines.append(f'        }}, {offset}}},')
    lines.extend(('    };', '}', ''))
    Path(path).write_text('\n'.join(lines), encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("dependencies", nargs="*", type=Path)
    parser.add_argument("--alias", action="append", default=[], metavar="NEEDED=SONAME")
    parser.add_argument("--cpp-plan", type=Path)
    parser.add_argument("--local-exec-offset", type=lambda value: int(value, 0), default=0)
    args = parser.parse_args()
    aliases = {}
    for item in args.alias:
        name, sep, soname = item.partition("=")
        if not sep or not name or not soname or name in aliases:
            parser.error(f"Invalid alias: {item}")
        aliases[name] = soname
    root, deps = Module(args.root), [Module(p) for p in args.dependencies]
    plan = build_plan(root, deps, aliases)
    if args.cpp_plan:
        write_runtime_plan(args.cpp_plan, plan, [root, *deps], local_exec_offset=args.local_exec_offset)
    print(json.dumps(plan, indent=2, ensure_ascii=True))
    return 0 if plan["dependencies_resolved"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
