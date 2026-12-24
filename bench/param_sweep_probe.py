import json, sys, pathlib, hashlib, re
sys.path.insert(0,'bench')
import sig_check as sc, render_oracle as ro
cands=[]
for d in sorted(pathlib.Path("bench/results/efficacy").glob("*.json")):
    try: recs=json.loads(d.read_text())
    except Exception: continue
    if not isinstance(recs,list): continue
    for r in recs:
        c=r.get("code") or ""
        if not c.strip() or r.get("category")!="dynamics": continue
        try:
            if not sc.check(c): continue
        except sc.NormalizeError: continue
        try:
            res=ro.analyse(c)
            if res.get("rendered") and res["measurement"]["ok"]:
                cands.append((r.get("effect_id"), r.get("tier"), c))
        except Exception: pass
seen=set(); uniq=[]
for e,t,c in cands:
    h=hashlib.sha1(c.encode()).hexdigest()
    if h in seen: continue
    seen.add(h); uniq.append((e,t,c))
print(f"{len(uniq)} flagged-but-safe-at-defaults patches\n", flush=True)
SL=re.compile(r'(hslider|nentry)\s*\(\s*("(?:[^"\\]|\\.)*")\s*,\s*([-\d.eE+]+)\s*,\s*([-\d.eE+]+)\s*,\s*([-\d.eE+]+)\s*,\s*([-\d.eE+]+)\s*\)')
broke=0
for eid, tier, code in uniq:
    print(f"--- {eid} {tier}", flush=True)
    for which, pick in (("min", 3), ("max", 4)):
        touched=[False]
        def sub(m, pick=pick, touched=touched):
            g=list(m.groups())
            if re.search(r'thresh|level|floor|gate', g[1], re.I):
                g[2]=g[pick]; touched[0]=True
            return f"{g[0]}({g[1]},{g[2]},{g[3]},{g[4]},{g[5]})"
        mutated = SL.sub(sub, code)
        if not touched[0]:
            print(f"    threshold->{which}: no threshold-like control present", flush=True); continue
        try:
            res = ro.analyse(mutated)
            if not res.get("rendered"):
                print(f"    threshold->{which}: did not render", flush=True); continue
            m=res["measurement"]
            bad = not m["ok"]; broke += bad
            print(f"    threshold->{which}: ok={m['ok']} codes={m.get('codes') or []} "
                  f"rms={m.get('rms_ratio_db'):+.1f} dB {'  <== BREAKS' if bad else ''}", flush=True)
        except Exception as e:
            print(f"    threshold->{which}: {type(e).__name__}: {str(e)[:50]}", flush=True)
print(f"\n>>> {broke} of these flagged-but-default-safe patches BREAK at a parameter extreme", flush=True)
