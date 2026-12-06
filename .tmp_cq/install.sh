#!/bin/bash
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
if ! command -v g++ >/dev/null; then
  apt-get update -qq
  apt-get install -y -qq g++ make python3 >/tmp/apt.log
fi
python3 - <<'PY'
import zipfile, pathlib
p = pathlib.Path("/tmp/cqpkg")
p.mkdir(exist_ok=True)
zipfile.ZipFile("/work/tools/code_conquest_cli-0.1.0-py3-none-any.whl").extractall(p)
PY
cd /work/Engine && make
cd /work/mybot_v2 && make && chmod +x bot
cd /work/Engine/starter_bots/cpp && make && chmod +x bot || true
echo INSTALLED
