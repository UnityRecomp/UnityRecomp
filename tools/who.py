"""Helps identify an unbound runtime function reported at run time: the
managed method around the call site, the function's first instructions,
its callees (with known names) and the string literals it references.

usage: python -I who.py GAME_DIR TARGET_HEX [CALLER_LR_HEX]
"""
import bisect, json, os, sys
import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elf_functions import Image


def main():
    gdir, target = sys.argv[1], int(sys.argv[2], 16)
    lr = int(sys.argv[3], 16) if len(sys.argv) > 3 else None
    cfg = json.load(open(os.path.join(gdir, "pipeline.json")))
    img = Image(cfg["so"])
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    names = {int(k, 16): v["name"] for k, v in json.load(open(os.path.join(gdir, "runtime_names.json"))).items()}
    funcs = {f["addr"]: f for f in json.load(open(os.path.join(gdir, "functions.json")))["functions"]}
    methods = sorted(json.load(open(os.path.join(gdir, "methods.json"))), key=lambda m: m["addr"])
    addrs = [m["addr"] for m in methods]
    ro0, ro1 = img.sections[".rodata"]
    if lr:
        i = bisect.bisect_right(addrs, lr) - 1
        print("caller: %#x in %s" % (lr, methods[i]["sig"] if i >= 0 else "?"))
        for x in md.disasm(img.read(lr - 24, 24), lr - 24):
            print("   %x %s %s" % (x.address, x.mnemonic, x.op_str))
    f = funcs.get(target)
    size = f["size"] if f else 64
    print("target %#x size %d" % (target, size))
    regs = {}
    for k, x in enumerate(md.disasm(img.read(target, min(size, 4000)), target)):
        ops = [o.strip() for o in x.op_str.split(",")]
        note = ""
        if x.mnemonic in ("bl", "b") and x.op_str.startswith("#0x"):
            t = int(x.op_str[1:], 16)
            if not target <= t < target + size:
                note = names.get(t, "?")
        if x.mnemonic == "adrp":
            regs[ops[0]] = int(ops[1][1:], 16)
        elif x.mnemonic == "add" and len(ops) == 3 and ops[1] in regs and ops[2].startswith("#"):
            va = regs[ops[1]] + int(ops[2][1:], 16)
            if ro0 <= va < ro1:
                raw = img.read(va, 120)
                note = repr(raw[:raw.find(b"\0")].decode("utf-8", "replace"))
        if k < 14 or note:
            print("   %x %-6s %-30s %s" % (x.address, x.mnemonic, x.op_str, note))


if __name__ == "__main__":
    main()
