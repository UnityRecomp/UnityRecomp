"""Read-only audit of generated-code families. Run from UnityRecomp root."""
import json, sys, re
from pathlib import Path
from collections import defaultdict, Counter
from bisect import bisect_left
import capstone
sys.path.insert(0, str(Path('tools').resolve()))
from elf_functions import Image

root = Path('jogos') / (sys.argv[1] if len(sys.argv)>1 else 'Suspects')
def read(name):
    return json.loads((root / name).read_text(encoding='utf-8-sig'))
rows = read('runtime_audit.json')['rows']
functions = {f['addr']: f for f in read('functions.json')['functions']}
generated = set(read('generated.json')['generated'])
names = read('runtime_names.json')
frontier = {f['addr']: f for f in read('frontier.json')['frontier']}
img = Image(str(root / 'apk/lib/arm64-v8a/libil2cpp.so'))
md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
markers = {0xf8426c,0xf6cc10,0xf6cc34} # verified Suspects addresses only

def fingerprint(a):
    f = functions.get(a, {})
    n = f.get('size')
    if not isinstance(n,int) or n <= 0 or n % 4: return None
    try:
        raw = img.read(a,n)
        if len(raw)!=n: return None
        out=[]; count=0
        for p,s,m,o in md.disasm_lite(raw,a):
            count+=s
            # Keep direct external calls exact, normalize internal branch offsets.
            # Mask ADR/ADRP relocatable address only; keep all other operands.
            if m in ('adr','adrp'):
                o=re.sub(r'#(?:0x[0-9a-f]+|\d+)$','#ADDR',o)
            elif m in ('b','bl','cbz','cbnz','tbz','tbnz') or m.startswith('b.'):
                match=re.search(r'#(0x[0-9a-f]+|\d+)$',o)
                if match:
                    t=int(match.group(1),0)
                    if a<=t<a+n: o=o[:match.start()]+'#LOCAL'+str(t-a)
            out.append((m,o))
        return tuple(out) if count==n else None
    except (ValueError,TypeError,KeyError,IndexError,capstone.CsError):
        return None

pending={int(r['addr'],16):r for r in rows if int(r['addr'],16) in frontier and int(r['addr'],16) not in generated and r['addr'] not in names}
byfp=defaultdict(list)
for a in pending:
    fp=fingerprint(a)
    if fp: byfp[fp].append(a)
sizes={functions[a]['size'] for a in pending if a in functions and functions[a].get('size')}
anchors=defaultdict(list)
# Only known generated .text functions, excluding named runtime symbols.
for a in sorted(generated):
    f=functions.get(a,{})
    if f.get('sec')!='.text' or f.get('size') not in sizes or hex(a) in names: continue
    fp=fingerprint(a)
    if fp in byfp: anchors[fp].append(a)
# Also group by complete call sequence reported by the original audit.
callgroups=defaultdict(list)
for a,r in pending.items():
    if r.get('size'):
        callgroups[(r['size'],tuple(int(c['addr'],16) for c in r.get('calls',[])))].append(a)
matched=[]; families=[]; samples=[]
for fp,addrs in byfp.items():
    if fp not in anchors: continue
    matched.extend(addrs)
    families.append({'pending':[hex(a) for a in sorted(addrs)],'generated_anchors':[hex(a) for a in anchors[fp]],'instruction_count':len(fp)})
for (size,calls),addrs in sorted(callgroups.items(),key=lambda kv:(-len(kv[1]),kv[1][0])):
    if len(addrs)<3: continue
    a=addrs[0]
    f=functions.get(a,{})
    ins=[]
    try:
        ins=[f'{p:#x} {m} {o}' for p,s,m,o in md.disasm_lite(img.read(a,size),a)]
    except Exception as e: ins=[str(e)]
    samples.append({'size':size,'count':len(addrs),'addresses':[hex(x) for x in addrs], 'calls':[{'addr':hex(x),'section':functions.get(x,{}).get('sec'),'generated':x in generated,'name':names.get(hex(x))} for x in calls], 'known_codegen_markers':len(set(calls)&markers) if root.name=='Suspects' else None,'sample_asm':ins})
result={'pending':len(pending),'full_instruction_pattern_matches':len(matched),'matched_families':families,'repeated_call_families':samples,'note':'Candidates only; fingerprint masks ADR/ADRP addresses; call groups alone do not prove equivalence. No changes to runtime or generated tables.'}
(root/'generated_families.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
print('PENDING:',len(pending))
print('MATCHED KNOWN GENERATED PATTERNS:',len(matched))
print('REPEATED CALL FAMILIES:',len(samples))
print('REPORT:',root/'generated_families.json')
