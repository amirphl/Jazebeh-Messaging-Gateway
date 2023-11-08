#!/usr/bin/env bash
set -euo pipefail

readonly clang_format="${CLANG_FORMAT:-clang-format}"
command -v "${clang_format}" >/dev/null 2>&1 || {
    echo "Missing required command: ${clang_format}" >&2
    exit 1
}

shopt -s globstar nullglob
files=(src/**/*.cpp src/**/*.hpp src/**/*.hpp.in tests/**/*.cpp tests/**/*.hpp)

if ((${#files[@]} == 0)); then
    echo "No C++ files found" >&2
    exit 1
fi

"${clang_format}" --dry-run --Werror "${files[@]}"
