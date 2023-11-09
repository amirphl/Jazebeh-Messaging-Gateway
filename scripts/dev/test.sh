#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "${root}"
if [[ ! -f CMakeUserPresets.json ]]; then
    echo "Run the documented Conan install first" >&2
    exit 1
fi
cmake --build --preset conan-release --parallel
ctest --preset conan-release --output-on-failure
