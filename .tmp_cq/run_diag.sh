#!/bin/bash
set -euo pipefail
export PYTHONPATH=/tmp/cqpkg
cd /work
python3 -m cq run mybot_v2 --vs python -s 1 --json > /tmp/g1.json || true
python3 -m cq run mybot_v2 --vs cpp -s 1 --json > /tmp/g2.json || true
python3 -m cq run mybot_v2 --vs python -s 7 --json > /tmp/g3.json || true
python3 - <<'PY'
import json,glob,os
for p in ["/tmp/g1.json","/tmp/g2.json","/tmp/g3.json"]:
    print("====", p)
    print(open(p).read())
print("==== last matches")
os.system("python3 -m cq matches")
PY
echo "==== logs python seed1"
python3 -m cq logs -n 40 || true
