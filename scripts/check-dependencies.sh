#!/usr/bin/env bash
set -euo pipefail

command -v conan >/dev/null 2>&1 || {
    echo "Missing required command: conan" >&2
    exit 1
}

readonly profile="${CONAN_PROFILE:-conan/profiles/linux-gcc13}"
mkdir -p build

if [[ -x .venv/bin/python ]]; then
    python=.venv/bin/python
else
    python=python3
fi

conan graph info . \
    --profile:all="${profile}" \
    --lockfile=conan.lock \
    --no-remote \
    --format=json >build/dependency-graph.json

"${python}" - <<'PY'
import json
from pathlib import Path

graph = json.loads(Path("build/dependency-graph.json").read_text())["graph"]
errors = [str(graph["error"])] if graph.get("error") else []
for node in graph["nodes"].values():
    reasons = []
    if node.get("binary") in {"Invalid", "Missing"}:
        reasons.append(node["binary"])
    if node.get("invalid_build"):
        reasons.append("invalid build")
    if node.get("info_invalid"):
        reasons.append(str(node["info_invalid"]))
    if reasons:
        errors.append(f"{node.get('ref', node['id'])}: {', '.join(reasons)}")
if errors:
    raise SystemExit("Dependency graph validation failed:\n" + "\n".join(errors))
PY

"${python}" -m pip_audit --requirement requirements-dev.txt
