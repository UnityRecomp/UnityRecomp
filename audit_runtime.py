"""Read-only audit of unresolved UnityRecomp runtime calls (except report files).
Run from project root: python audit_runtime.py Suspects
No bindings are applied, and no translation or compilation is started.
"""
import collections
import difflib
import json
import sys
from pathlib import Path

ROOT = Path.cwd()
GAME = sys.argv[1] if len(sys.argv) > 1 else 'Suspects'
D = ROOT / 'jogos' / GAME
sys.path.insert(0, str(ROOT / 'tools'))
import match_runtime_elf as m


def read(p):
    return json.loads(p.read_text(encoding='utf-8-sig'))


def name_of(x):
    return x.get('name') if isinstance(x, dict) else x


def addr_key(x):
    return int(x, 16) if isinstance(x, str) else int(x)


def full_body(code, addr, limit=None):
    # load_reference ordinarily calls body(code, 0), limiting it to 24 insns.
    return original_body(code, addr, limit=len(code)//4 + 1 if limit is None else limit)


original_body = m.body
m.body = full_body
fs = {x['addr']: x for x in read(D/'functions.json')['functions']}
frontier = read(D/'frontier.json')['frontier']
active = {addr_key(k): name_of(v) for k,v in read(D/'runtime_names.json').items() if name_of(v)}
generated = set(read(D/'generated.json')['generated'])
translated = {x['addr'] for x in read(D/'table.json')['functions']}
# Only audit targets not already assigned a name. Named-but-unbound imports
# are a separate problem, so report their count without claiming they're fixed.
pending = [f for f in frontier if not active.get(f['addr']) and not f.get('name') and f['addr'] not in translated]
versions = ('ref_arm64_2021.3.56f2', 'ref_arm64_2021.3.56f2_clang9', 'ref_arm64_2021.3.56f2_clang9_Os')
alt = {}
for p in sorted(D.glob('runtime_names*.json')):
    if p.name != 'runtime_names.json':
        alt[p.name] = {addr_key(k): v for k,v in read(p).items() if name_of(v)}

refs = []
exact_index = collections.defaultdict(list)
size_index = collections.defaultdict(list)
ref_by_name = collections.defaultdict(list)
for v in versions:
    p = ROOT/'build'/v
    if not p.is_dir():
        print('REFERENCE MISSING:', p, flush=True)
        continue
    print('Loading full reference:', v, flush=True)
    rr = m.load_reference(str(p))
    for n,r in rr.items():
        body = r['body']
        if not body:
            continue
        entry = {'name': n, 'obj': r['obj'], 'version': v, 'size': r['size'], 'body': body, 'calls': r['calls'], 'prefix': body[:24]}
        entry['counts'] = collections.Counter(entry['prefix'])
        refs.append(entry)
        ref_by_name[n].append(entry)
        size_index[r['size']].append(entry)
        if len(body)*4 == r['size']:
            exact_index[(r['size'],body)].append(entry)
if not refs:
    raise SystemExit('No reference objects found. Run from C:\\UnityRecomp.')

img = m.Image(str(D/'apk'/'lib'/'arm64-v8a'/'libil2cpp.so'))
active_inverse = collections.defaultdict(set)
for a,n in active.items():
    active_inverse[n].add(a)

def describe(r):
    return {k:r[k] for k in ('name','obj','version','size')}


def normalized(a,n):
    code = img.read(a,n)
    return full_body(code,a), list(m.md.disasm_lite(code,a))


def external_calls(ins,a,n):
    out=[]
    for ip,sz,mn,op in ins:
        if mn in ('bl','b') and op.startswith('#0x'):
            target=int(op[1:],16)
            if not a <= target < a+n:
                out.append(target)
    return out


def raw_pattern(ins,a,n):
    # Keep actual external destinations and all nonbranch operands, normalize
    # only internal branches by their offset from the function start.
    out=[]
    for ip,sz,mn,op in ins:
        if mn in ('b','bl','cbz','cbnz','tbz','tbnz') or mn.startswith('b.'):
            parts=op.rsplit('#',1)
            if len(parts)==2:
                try:
                    t=int(parts[1],0)
                    if a <= t < a+n:
                        op=parts[0]+'REL:'+str(t-a)
                except ValueError:
                    pass
        out.append((mn,op))
    return tuple(out)


# Verified examples from this game's earlier debugging; match the whole body
# and the actual call targets, not a fuzzy opcode signature.
patterns={}
if GAME=='Suspects':
    for a in (0xcfc044,0xc5a0fc):
        if a in fs and a in generated and a in translated:
            n=fs[a]['size']
            _,ins=normalized(a,n)
            patterns[raw_pattern(ins,a,n)]=a

sizes=sorted(size_index)
rows=[]
print('Frontier:',len(frontier),'unidentified untranslated:',len(pending),flush=True)
for i,f in enumerate(pending,1):
    a=f['addr']; n=f.get('size')
    if not isinstance(n,int) or isinstance(n,bool) or n<=0:
        n=fs.get(a,{}).get('size')
    row={'addr':hex(a),'size':n,'why':f.get('why'),'status':'UNKNOWN',
         'calls':[], 'reference_matches':{p:val[a] for p,val in alt.items() if a in val},
         'exact':[], 'exact_conflicts':{}}
    if not isinstance(n,int) or isinstance(n,bool) or n<=0:
        row['status']='SIZE_UNKNOWN'
        row['note']='No valid function size in frontier.json or functions.json'
        rows.append(row)
        if i%50==0 or i==len(pending): print(f'Audited {i}/{len(pending)}',flush=True)
        continue
    try:
        b,ins=normalized(a,n)
        if not ins:
            raise ValueError('No ARM64 instructions decoded')
    except (ValueError, TypeError, KeyError, IndexError, OverflowError) as e:
        row['status']='READ_ERROR'
        row['note']=f'{type(e).__name__}: {e}'
        rows.append(row)
        if i%50==0 or i==len(pending): print(f'Audited {i}/{len(pending)}',flush=True)
        continue
    calls=external_calls(ins,a,n)
    row['calls']=[{'addr':hex(x),'name':active.get(x)} for x in calls]
    known_calls={active[x] for x in calls if x in active}
    row['reference_matches']={p:val[a] for p,val in alt.items() if a in val}
    exact=exact_index.get((n,b),[]) if len(b)*4==n else []
    row['exact']=[describe(r) for r in exact]
    exact_names={r['name'] for r in exact}
    row['exact_conflicts']={nm:[hex(x) for x in sorted(active_inverse[nm]-{a})] for nm in exact_names if active_inverse[nm]-{a}}
    alt_names={name_of(x) for x in row['reference_matches'].values()}
    # Never promote these automatically: normalization loses some immediates.
    if raw_pattern(ins,a,n) in patterns:
        row['status']='GENERATED_PATTERN'
        row['pattern_source']=hex(patterns[raw_pattern(ins,a,n)])
    elif len(exact_names)==1 and len(b)>=6 and not row['exact_conflicts'] and (not alt_names or alt_names==exact_names):
        row['status']='EXACT_REVIEW'
    elif exact or alt_names:
        row['status']='CANDIDATE_REVIEW'
    # Rank approximate candidates only when the full signature has not given
    # a unique name. The first 24 insns are used here as a heuristic only.
    if row['status'] in ('UNKNOWN','CANDIDATE_REVIEW') and b:
        prefix=b[:24]; counts=collections.Counter(prefix)
        best={}; threshold=0.0
        for sz in sizes:
            if sz < n*0.5 or sz > n*2:
                continue
            for r in size_index[sz]:
                if not r['prefix']:
                    continue
                upper=2*sum(min(k,r['counts'].get(t,0)) for t,k in counts.items())/(len(prefix)+len(r['prefix']))
                if upper < threshold:
                    continue
                score=difflib.SequenceMatcher(None,prefix,r['prefix'],autojunk=False).ratio()
                nm=r['name']
                if nm in best and best[nm]['score']>=score:
                    continue
                if score < threshold:
                    continue
                best[nm]={**describe(r),'score':score,'known_callee_matches':sorted(known_calls.intersection(r['calls']))}
                if len(best)>5:
                    drop=min(best,key=lambda k:(best[k]['score'],len(best[k]['known_callee_matches'])))
                    del best[drop]
                if len(best)==5:
                    threshold=min(x['score'] for x in best.values())
        row['similar']=sorted(best.values(),key=lambda x:(x['score'],len(x['known_callee_matches'])),reverse=True)
        if row['status']=='UNKNOWN' and row['similar'] and row['similar'][0]['score']>=0.65:
            row['status']='CANDIDATE_REVIEW'
    rows.append(row)
    if i%50==0 or i==len(pending):
        print(f'Audited {i}/{len(pending)}',flush=True)

summary=dict(collections.Counter(x['status'] for x in rows))
# Prioritize the latest known fatal, if it still belongs to the frontier.
log=ROOT/'run'/GAME/'unityrecomp_recomp.log'
fatal=None
if log.exists():
    import re
    hits=re.findall(r'FATAL: translated code called runtime function (0x[0-9a-fA-F]+)',log.read_text(encoding='utf-8',errors='replace'))
    if hits:
        fatal=hex(int(hits[-1],16))
order={'EXACT_REVIEW':0,'GENERATED_PATTERN':1,'CANDIDATE_REVIEW':2,'UNKNOWN':3,'SIZE_UNKNOWN':4,'READ_ERROR':5}
rows.sort(key=lambda x:(x['addr']!=fatal,order[x['status']],int(x['addr'],16)))
result={'game':GAME,'frontier_total':len(frontier),'frontier_named':sum(bool(active.get(f['addr']) or f.get('name')) for f in frontier),'pending':len(pending),'summary':summary,'latest_fatal':fatal,'rows':rows}
json_path=D/'runtime_audit.json'; txt_path=D/'runtime_audit.txt'
json_path.write_text(json.dumps(result,indent=2,ensure_ascii=False),encoding='utf-8')
with txt_path.open('w',encoding='utf-8') as out:
    print('AUDIT',GAME,'frontier=',len(frontier),'pending=',len(pending),'latest fatal=',fatal,file=out)
    print('SUMMARY:',summary,file=out)
    print('All candidates require review; no bindings or classifications have been modified.',file=out)
    for r in rows:
        print('\n',r['addr'],r['size'],r['status'],r['why'],file=out)
        if 'note' in r: print('  note:',r['note'],file=out)
        for p,val in r['reference_matches'].items(): print('  matcher:',p,name_of(val),file=out)
        for x in r['exact']: print('  exact:',x['name'],x['version'],x['obj'],file=out)
        for n,addrs in r['exact_conflicts'].items(): print('  already mapped:',n,addrs,file=out)
        if 'pattern_source' in r: print('  generated pattern:',r['pattern_source'],file=out)
        for x in r.get('similar',[]): print('  approx:',round(x['score'],4),x['name'],x['obj'],x['version'],'known calls:',x['known_callee_matches'],file=out)
        if r['addr']==fatal: print('  calls:',r['calls'],file=out)
print('SUMMARY:',summary)
print('REPORT:',txt_path)
print('JSON:',json_path)
