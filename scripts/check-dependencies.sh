#!/usr/bin/env bash
set -euo pipefail

command -v conan >/dev/null 2>&1 || {
    echo "Missing required command: conan" >&2
    exit 1
}

readonly profile="${CONAN_PROFILE:-conan/profiles/linux-gcc13}"
mkdir -p build

conan graph info . \
    --profile:all="${profile}" \
    --lockfile=conan.lock \
    --no-remote \
    --format=json >build/dependency-graph.json

if [[ -x .venv/bin/python ]]; then
    python=.venv/bin/python
else
    python=python3
fi
"${python}" -m pip_audit --requirement requirements-dev.txt
