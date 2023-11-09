#!/usr/bin/env bash
set -euo pipefail

readonly build_dir="${1:-build/Release}"
readonly clang_tidy="${CLANG_TIDY:-clang-tidy}"

command -v "${clang_tidy}" >/dev/null 2>&1 || {
    echo "Missing required command: ${clang_tidy}" >&2
    exit 1
}

if [[ ! -f "${build_dir}/compile_commands.json" ]]; then
    echo "Missing ${build_dir}/compile_commands.json; configure the project first" >&2
    exit 1
fi

shopt -s globstar nullglob
files=(src/**/*.cpp tests/**/*.cpp)

if ((${#files[@]} == 0)); then
    echo "No C++ translation units found" >&2
    exit 1
fi

"${clang_tidy}" -p "${build_dir}" --use-color=false "${files[@]}"
