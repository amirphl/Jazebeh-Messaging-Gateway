#!/usr/bin/env bash
set -euo pipefail

if (( $# != 0 )); then
    echo "Usage: $0" >&2
    exit 2
fi

command -v conan >/dev/null 2>&1 || {
    echo "Missing conan. Activate the project virtual environment first." >&2
    exit 1
}

if [[ -z "${HTTPS_PROXY:-}${https_proxy:-}${ALL_PROXY:-}${all_proxy:-}" ]]; then
    echo "Warning: no HTTPS proxy is configured; Conan Center may be unreachable on some networks." >&2
fi

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "${root}"
conan install . \
    --profile:all=macos-jazebeh \
    --settings:all=compiler.cppstd=23 \
    --lockfile=conan.lock \
    --build=missing
