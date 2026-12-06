#!/usr/bin/env python3
import json, sys
from collections import Counter

path = sys.argv[1]
me = int(sys.argv[2]) if len(sys.argv) > 2 else 0
rep = json.load(open(path))
W, H = rep["width"], rep["height"]
print("map", W, H, "seed", rep["seed"], "players", rep["players"])
print("result", json.dumps(rep["result"], indent=2)[:2000])

turns = rep["turns"]
print("turns recorded", len(turns))

def snap(t):
    fr = turns[t]
    rovers = [r for r in fr["rovers"] if r[1] == me]
    banks = fr["banks"]
    return fr, rovers, banks

print("\n== timeline ==")
for t in [0, 1, 5, 10, 20, 40, 60, 80, 100, 150, 200, 250, 299]:
    if t >= len(turns):
        continue
    fr, rovers, banks = snap(t)
    desc = []
    for r in rovers:
        desc.append(f"id{r[0]} c{r[6]} @{r[2]},{r[3]} hp{r[4]} cargo{r[5]} st{r[7]}")
    print(f"t{fr['t']:3d} bank {banks} n={len(rovers)} | " + " ; ".join(desc))

# events of interest
spawns = deposits = mines = 0
print("\n== key events sample ==")
shown = 0
for fr in turns:
    for ev in fr.get("events", []):
        kind = ev[0]
        if kind == "spawn" and ev[2] == me:
            spawns += 1
            if shown < 30:
                print("spawn", fr["t"], ev); shown += 1
        if kind == "dep" :
            # dep rover id
            rid = ev[1]
            owner = None
            for r in fr["rovers"]:
                if r[0] == rid:
                    owner = r[1]
            if owner == me:
                deposits += 1
        if kind in ("warn",):
            pass
print("our deposits events", deposits, "spawns", spawns)

# idle detection: positions unchanged
print("\n== stuck streaks ==")
prev = {}
streak = Counter()
maxstreak = Counter()
for fr in turns:
    now = {r[0]: (r[2], r[3], r[5], r[6]) for r in fr["rovers"] if r[1] == me}
    for rid, st in now.items():
        if prev.get(rid) == st:
            streak[rid] += 1
            maxstreak[rid] = max(maxstreak[rid], streak[rid])
        else:
            streak[rid] = 0
    prev = now
print("max unchanged state streak", dict(maxstreak))
