#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
role=""
dry=()
while (($#)); do
    case "$1" in
        --role) [[ $# -ge 2 ]] || exit 2; role="$2"; shift ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 --role app|data|observability|single [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
[[ "${role}" =~ ^(app|data|observability|single)$ ]] || { echo "A valid --role is required" >&2; exit 2; }
operation_init "bootstrap-${role}" "${dry[@]}"
require_commands apt-get docker ufw timedatectl
if [[ ! -r /etc/os-release ]]; then echo "Cannot identify host OS" >&2; exit 1; fi
source /etc/os-release
[[ "${ID}" == ubuntu && "${VERSION_ID}" == 24.04 ]] || { echo "Ubuntu 24.04 is required" >&2; exit 1; }
if [[ ${EUID} -ne 0 && "${OPERATION_DRY_RUN}" != true ]]; then echo "Run as root" >&2; exit 1; fi
run_operation apt-get update
run_operation apt-get install -y ca-certificates curl gnupg docker.io docker-compose-plugin ufw logrotate
run_operation timedatectl set-ntp true
run_operation groupadd -f jazebeh
run_operation useradd --system --gid jazebeh --home-dir /var/lib/jazebeh --create-home jazebeh
run_operation install -d -o jazebeh -g jazebeh -m 0750 /var/lib/jazebeh /var/lib/jazebeh/archive /etc/jazebeh
run_operation ufw --force reset
run_operation ufw default deny incoming
run_operation ufw default allow outgoing
run_operation ufw allow OpenSSH
if [[ "${role}" == app ]]; then
    run_operation ufw allow 80/tcp
    run_operation ufw allow 443/tcp
fi
if [[ "${role}" == single ]]; then
    # One host serves the gateway behind HAProxy HTTPS on the configurable port.
    run_operation ufw allow "${JAZEBEH_PUBLIC_PORT:-8443}"/tcp
fi
run_operation ufw --force enable
run_operation systemctl enable --now docker
