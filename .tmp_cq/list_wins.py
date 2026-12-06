#!/usr/bin/env python3
import json, os, subprocess, sys
os.chdir("/work")
eng = "/work/Engine/conquest"
me = "/work/mybot_v2"
opps = {"python": "/work/Engine/starter_bots/python", "cpp": "/work/Engine/starter_bots/cpp"}
for name, opp in opps.items():
    wins = []
    for seed in range(1, 21):
        for seat, bots in ((0, [me, opp]), (1, [opp, me])):
            out = f"/tmp/res_{name}_{seed}_{seat}.json"
            subprocess.check_call([eng, "-s", str(seed), "--results", out, "--replay", "", "-q"] + bots)
            res = json.load(open(out))
            q = res["players"][seat]
            if res["winner"] == seat:
                wins.append(f"{seed}{'ab'[seat]} score {q['score']}")
    print(name, "wins:", ", ".join(wins) if wins else "none")
