#!/usr/bin/env python3
"""A3: replay "seen" rules offline on the effect dump of calsim::seen_dump.

  CENTURION_SEEN_DUMP=/tmp/seen.jsonl cargo test -p centurion-helpers --release --bin centurion-calibrate \
      calsim::seen_dump -- --ignored --exact
  python3 scripts/seen_rules.py /tmp/seen.jsonl

Prints the false-seen rate (no-effect knobs) and the detection rate (knobs with a visible effect >= 3
posterior sd) per scenario for the old posterior z (p=0) and the shrinkage-adjusted z (p=1).
"""
import json,math,sys,collections
from statistics import NormalDist
N=NormalDist()
rows=[json.loads(l) for l in open(sys.argv[1])]
def enter(m,alpha=0.05): return N.inv_cdf(1-alpha/(2*max(m,1)))
# group per run,seed,key
G=collections.defaultdict(list)
for r in rows:
    if r.get('failed'): continue
    G[(r['run'],r['seed'],r['key'])].append(r)
def knob_stats(effs):
    out=[]
    for r in effs:
        o=r['old']; n=r['new']
        if not o or not n: continue
        mo,vo=o; mn,vn=n
        if not(all(map(math.isfinite,[mo,vo,mn,vn])) and vo>0 and vn>0): continue
        k=vo/vn
        out.append(dict(zo=abs(mo)/math.sqrt(vo),k=k,truth=r['truth'],vo=vo))
    return out
K={}
for key,effs in G.items():
    e=knob_stats(effs)
    strong=any(abs(x['truth'])>=3*math.sqrt(x['vo']) for x in e)
    K[key]=dict(e=e,null=effs[0]['null'],strong=strong)
def rates(rule,runs):
    res={}
    for run in runs:
        f=fn=d=dn=0
        for (r,s,k),v in K.items():
            if r!=run: continue
            seen=rule(v['e'])
            if v['null']: f+=seen; fn+=1
            elif v['strong']: d+=seen; dn+=1
        res[run]=(f/fn if fn else float('nan'),d/dn if dn else float('nan'),fn,dn)
    return res
def zp(p,floor=0.5): 
    def rule(e):
        m=len(e)
        if not m: return False
        z=max(x['zo']/max(x['k'],floor)**(p/2) for x in e)
        return z>=enter(m)
    return rule
if __name__=='__main__':
    runs=sorted({k[0] for k in K})
    for name,rule in [('old',zp(0)),('new',zp(1))]:
        print(name)
        for run,(f,d,fn,dn) in rates(rule,runs).items(): print(f'  {run:12} false {f:.3f} (n{fn}) detect {d:.3f} (n{dn})')
