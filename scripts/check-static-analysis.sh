#!/usr/bin/env bash
set -euo pipefail

readonly build_dir="${1:-build/Release}"
readonly clang_tidy="${CLANG_TIDY:-clang-tidy}"
readonly jobs="${JAZEBEH_STATIC_ANALYSIS_JOBS:-4}"
if [[ "${clang_tidy}" == */* ]]; then
    run_clang_tidy="${RUN_CLANG_TIDY:-${clang_tidy%/*}/run-clang-tidy}"
else
    run_clang_tidy="${RUN_CLANG_TIDY:-run-clang-tidy}"
fi
readonly run_clang_tidy

command -v "${clang_tidy}" >/dev/null 2>&1 || {
    echo "Missing required command: ${clang_tidy}" >&2
    exit 1
}
command -v "${run_clang_tidy}" >/dev/null 2>&1 || {
    echo "Missing required command: ${run_clang_tidy}" >&2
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

"${run_clang_tidy}" \
    -clang-tidy-binary "${clang_tidy}" \
    -p "${build_dir}" \
    -j "${jobs}" \
    -quiet \
    -use-color=false \
    "${files[@]}"
