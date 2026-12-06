#!/bin/bash
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq g++ make python3 >/tmp/apt.log
python3 --version
g++ --version | head -1
python3 - <<'PY'
import zipfile, pathlib
p = pathlib.Path("/tmp/cqpkg")
p.mkdir(exist_ok=True)
zipfile.ZipFile("/work/tools/code_conquest_cli-0.1.0-py3-none-any.whl").extractall(p)
PY
export PYTHONPATH=/tmp/cqpkg
cd /work/Engine
make
cd /work/mybot_v2
make
chmod +x bot
cd /work
python3 -m cq setup Engine
python3 -m cq check mybot_v2
