#!/usr/bin/env bash
set -euo pipefail

readonly profile="${CONAN_PROFILE:-conan/profiles/linux-gcc13}"
readonly recipe='util-linux-libuuid/2.39.2#1dfa3ed14bda06d72ffda9104262e4a5'
readonly old_url='https://mirrors.edge.kernel.org/pub/linux/utils/util-linux/v2.39/util-linux-2.39.2.tar.xz'
readonly new_url='https://www.kernel.org/pub/linux/utils/util-linux/v2.39/util-linux-2.39.2.tar.xz'

conan graph info . \
    --profile:all="${profile}" \
    --lockfile=conan.lock \
    "$@" >/dev/null

recipe_path="$(conan cache path "${recipe}")"
python3 - "${recipe_path}/conandata.yml" "${old_url}" "${new_url}" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
old_url = sys.argv[2]
new_url = sys.argv[3]
content = path.read_text()
if old_url in content:
    path.write_text(content.replace(old_url, new_url))
elif new_url not in content:
    raise SystemExit(f"Unexpected locked source definition in {path}")
PY
