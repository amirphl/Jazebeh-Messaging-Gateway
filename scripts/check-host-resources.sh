#!/usr/bin/env bash
# Phase 12 resource measurement: compare the host against the single-server
# budget (12 GB available RAM, 36 CPU cores, 100 GB available SSD). Fails when
# the host is below budget unless --warn-only is passed. Use --json for
# machine-readable output.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/lib/operations.sh
source "${root}/scripts/lib/operations.sh"

json=false
warn_only=false
mountpoint="/"
while (($#)); do
    case "$1" in
        --json) json=true ;;
        --warn-only) warn_only=true ;;
        --mountpoint) [[ $# -ge 2 ]] || exit 2; mountpoint="$2"; shift ;;
        *) echo "Usage: $0 [--json] [--warn-only] [--mountpoint PATH]" >&2; exit 2 ;;
    esac
    shift
done

require_commands awk df
budget_ram_gb="${JAZEBEH_BUDGET_RAM_GB:-12}"
budget_cores="${JAZEBEH_BUDGET_CORES:-36}"
budget_disk_gb="${JAZEBEH_BUDGET_DISK_GB:-100}"

# Total RAM in MB, preferring Linux /proc/meminfo with a macOS fallback.
if [[ -r /proc/meminfo ]]; then
    total_ram_mb="$(awk '/MemTotal/{print int($2/1024)}' /proc/meminfo)"
else
    total_ram_mb="$(sysctl -n hw.memsize 2>/dev/null | awk '{print int($1/1024/1024)}')"
fi
total_ram_gb="$((total_ram_mb / 1024))"

# Available CPU cores.
if command -v nproc >/dev/null 2>&1; then
    cores="$(nproc)"
else
    cores="$(sysctl -n hw.ncpu 2>/dev/null)"
fi

# Free space in GB on the SSD mountpoint (1K blocks).
free_disk_gb="$(df -kP "${mountpoint}" | awk 'NR==2 {print int($4/1024/1024)}')"

report() {
    if [[ "${json}" == true ]]; then
        printf '{"total_ram_gb":%d,"cpu_cores":%d,"free_disk_gb":%d,"mountpoint":"%s",' \
            "${total_ram_gb}" "${cores}" "${free_disk_gb}" "${mountpoint}"
        printf '"budget":{"ram_gb":%d,"cores":%d,"disk_gb":%d}}\n' \
            "${budget_ram_gb}" "${budget_cores}" "${budget_disk_gb}"
    else
        printf 'RAM: %d GB available (%d GB budget)\n' "${total_ram_gb}" "${budget_ram_gb}"
        printf 'CPU cores: %d (%d budget)\n' "${cores}" "${budget_cores}"
        printf 'SSD free on %s: %d GB (%d GB budget)\n' "${mountpoint}" "${free_disk_gb}" "${budget_disk_gb}"
    fi
}

shortfalls=()
(( total_ram_gb >= budget_ram_gb )) || shortfalls+=("RAM ${total_ram_gb}/${budget_ram_gb} GB")
(( cores >= budget_cores )) || shortfalls+=("CPU cores ${cores}/${budget_cores}")
(( free_disk_gb >= budget_disk_gb )) || shortfalls+=("SSD free ${free_disk_gb}/${budget_disk_gb} GB")

if (( ${#shortfalls[@]} > 0 )); then
    report
    printf 'Host is below the single-server budget: %s\n' "$(IFS='; '; echo "${shortfalls[*]}")" >&2
    if [[ "${warn_only}" == true ]]; then
        exit 0
    fi
    exit 1
fi

report
