#!/usr/bin/env bash
# Render and validate HAProxy configuration from the inventory.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
INVENTORY_HELPER="${ROOT_DIR}/scripts/lib/inventory.py"
HAPROXY_TEMPLATE="${ROOT_DIR}/deploy/haproxy.cfg"

# haproxy_render_config INVENTORY DESTINATION
# Render the HAProxy configuration for the given inventory to DESTINATION.
# Only the active slot of each application node receives traffic.
haproxy_render_config() {
    local inventory="$1" destination="$2"
    local server_lines="" active_slot api_port
    while read -r host _eip _ssh; do
        [[ -n "${host}" ]] || continue
        active_slot="$(python3 "${INVENTORY_HELPER}" --inventory "${inventory}" app-field "${host}" active_slot)"
        read -r api_port _workers_port <<< "$(python3 "${INVENTORY_HELPER}" --inventory "${inventory}" slot "${host}" "${active_slot}")"
        server_lines+="    server ${host}-${active_slot} ${host}:${api_port} check inter 3s fall 3 rise 2"$'\n'
    done < <(python3 "${INVENTORY_HELPER}" --inventory "${inventory}" list-apps)
    if [[ -z "${server_lines}" ]]; then
        echo "inventory has no application nodes" >&2
        return 1
    fi
    local line
    {
        while IFS= read -r line; do
            if [[ "${line}" == *"# __BACKEND_SERVERS__"* ]]; then
                printf '%s' "${server_lines}"
            else
                printf '%s\n' "${line}"
            fi
        done < "${HAPROXY_TEMPLATE}"
    } > "${destination}"
}

# Validate a candidate on the HAProxy host before replacing its live file.
haproxy_apply_config() {
    local target="$1" config="$2"
    local candidate="/etc/haproxy/.$(basename "${config}").cfg"
    remote_copy_to "${target}" "${config}" "${candidate}" || return
    remote_run "${target}" bash -c '
        set -eu
        candidate="$1"
        live=/etc/haproxy/haproxy.cfg
        previous="$(mktemp /etc/haproxy/.previous.XXXXXX)"
        trap '\''rm -f -- "$candidate" "$previous"'\'' EXIT
        haproxy -c -f "$candidate"
        chmod 0644 "$candidate"
        had_live=false
        if [[ -f "$live" ]]; then
            cp -p -- "$live" "$previous"
            had_live=true
        fi
        mv -f -- "$candidate" "$live"
        if ! systemctl reload haproxy; then
            if [[ "$had_live" == true ]]; then
                mv -f -- "$previous" "$live"
                systemctl reload haproxy || echo "HAProxy could not reload its previous configuration" >&2
            else
                rm -f -- "$live"
            fi
            exit 1
        fi
    ' bash "${candidate}"
}
