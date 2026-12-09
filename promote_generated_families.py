"""Conservative Suspects generated-family promotion. Dry run by default."""
import argparse, json, re, sys, shutil, datetime
from pathlib import Path
from collections import Counter
import capstone

ap=argparse.ArgumentParser()
ap.add_argument("--apply",action="store_true")
args=ap.parse_args()
root=Path("jogos/Suspects")
sys.path.insert(0,str(Path("tools").resolve()))
from elf_functions import Image
def load(p):
    return json.loads(p.read_text(encoding="utf-8-sig"))
gp,fp=root/"generated.json",root/"frontier.json"
g,f=load(gp),load(fp)
funcs={x["addr"]:x for x in load(root/"functions.json")["functions"]}
front={x["addr"]:x for x in f["frontier"]}
gen=set(g["generated"])
names=load(root/"runtime_names.json")
alternates={}
for p in root.glob("runtime_names_clang*.json"):
    alternates.update(load(p))
report=load(root/"generated_families.json")
img=Image(str(root/"apk/lib/arm64-v8a/libil2cpp.so"))
md=capstone.Cs(capstone.CS_ARCH_ARM64,capstone.CS_MODE_ARM)
markers={0xf8426c,0xf6cc10,0xf6cc34}
imm=re.compile(r"#-?(?:0x[0-9a-f]+|\d+)")
target=re.compile(r"#(0x[0-9a-f]+|\d+)$")
def fingerprint(ins,a,n):
    out=[]; calls=[]
    for pc,m,o in ins:
        if m in ("b","bl","cbz","cbnz","tbz","tbnz") or m.startswith("b."):
            t=target.search(o)
            if t:
                v=int(t.group(1),0)
                if a<=v<a+n:
                    o=o[:t.start()]+"#LOCAL"+str(v-a)
                else:
                    o=o[:t.start()]+"#EXT"+hex(v)
                    if m in ("b","bl"): calls.append(v)
        elif m in ("adr","adrp","ldr","ldrb","ldrh","ldrsw","str","strb","strh","ldur","stur","add"):
            # Allow differing metadata/global displacements; retain registers,
            # opcodes, all branch offsets, external targets, and other immediates.
            o=imm.sub("#IMM",o)
        out.append((m,o))
    return tuple(out),tuple(calls)
def decode(a,n):
    raw=img.read(a,n)
    ins=[(pc,m,o.strip()) for pc,s,m,o in md.disasm_lite(raw,a)]
    if len(raw)!=n or len(ins)*4!=n: raise ValueError("incomplete disassembly")
    return ins
accepted=set(); skipped=Counter(); details=[]
for fam in report["repeated_call_families"]:
    n=fam["size"]; addresses=[int(x,16) for x in fam["addresses"]]
    base=addresses[0]
    if not isinstance(n,int) or n<=0 or not (markers & {int(x["addr"],16) for x in fam["calls"]}):
        skipped["no_codegen_marker"]+=len(addresses); continue
    # Check the supplied sample against the actual local binary.
    sample=[]
    for line in fam["sample_asm"]:
        parts=line.strip().split(None,2)
        sample.append((int(parts[0],16),parts[1],parts[2] if len(parts)>2 else ""))
    expected=fingerprint(sample,base,n)
    if len(sample)*4!=n or fingerprint(decode(base,n),base,n)!=expected:
        raise SystemExit("Report does not match current ELF at "+hex(base))
    if expected[1]!=tuple(int(x["addr"],16) for x in fam["calls"]):
        skipped["call_report_mismatch"]+=len(addresses); continue
    hits=[]
    for a in addresses:
        if a in gen or a not in front: skipped["not_pending"]+=1; continue
        if front[a].get("name") or hex(a) in names or hex(a) in alternates:
            skipped["named_or_reference_candidate"]+=1; continue
        x=funcs.get(a,{})
        if x.get("sec")!=".text" or x.get("size")!=n:
            skipped["section_or_size"]+=1; continue
        if not (0xc50000<=a<0xf40000):
            skipped["outside_reviewed_region"]+=1; continue
        try:
            if fingerprint(decode(a,n),a,n)!=expected:
                skipped["different_structure"]+=1; continue
        except (ValueError,TypeError,KeyError,IndexError,capstone.CsError):
            skipped["read_error"]+=1; continue
        accepted.add(a); hits.append(hex(a))
    details.append({"sample":hex(base),"accepted":hits,"total":len(addresses)})
out=root/"generated_batch_plan.json"
out.write_text(json.dumps({"accepted":sorted(accepted),"skipped":dict(skipped),"families":details},indent=2),encoding="utf-8")
print("APPROVED FOR EXPERIMENTAL TRANSLATION:",len(accepted))
print("SKIPPED:",dict(skipped))
print("PLAN:",out)
if not args.apply:
    print("DRY RUN: generated.json and frontier.json unchanged.")
    raise SystemExit(0)
if not accepted:
    raise SystemExit("No candidates; nothing changed.")
stamp=datetime.datetime.now().strftime("%Y%m%d_%H%M%S_%f")
for p in (gp,fp):
    backup=p.with_name(p.name+".bak_families_"+stamp)
    shutil.copy2(p,backup)
    print("BACKUP:",backup)
g["generated"]=sorted(gen|accepted)
g.setdefault("outside_section",{}).update({str(a):"manual_generated_family" for a in accepted})
f["frontier"]=[x for x in f["frontier"] if x["addr"] not in accepted]
# Keep previous translations and bindings intact.
for p,data in ((gp,g),(fp,f)):
    temp=p.with_name(p.name+".tmp_families")
    temp.write_text(json.dumps(data,indent=1),encoding="utf-8")
for p in (gp,fp):
    p.with_name(p.name+".tmp_families").replace(p)
print("APPLIED:",len(accepted))
print("Next: dur.bat translate Suspects")
