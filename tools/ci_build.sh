#!/bin/bash
# Preserve build status and expose compiler errors through the Checks API too.
set -euo pipefail
log=$(mktemp)
trap 'rm -f "$log"' EXIT
status=0
cmake --build "$1" --parallel 2 2>&1 | tee "$log" || status=$?
if [ "$status" -ne 0 ]; then
  python3 - "$log" <<'PY'
import pathlib
import sys
lines = pathlib.Path(sys.argv[1]).read_text(errors="replace").splitlines()
errors = [line for line in lines if "error:" in line or "undefined reference" in line or "ld.lld:" in line]
for line in errors[:30]:
    escaped = line.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")
    print("::error::" + escaped)
PY
fi
exit "$status"
