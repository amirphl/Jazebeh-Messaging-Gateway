#!/usr/bin/env python3
"""Read-only helper that exposes the production inventory to shell scripts.

Every command prints one value or one value per line on stdout and exits
non-zero on error, so shell scripts can consume it without parsing YAML.

The production deliverable pins PyYAML in requirements-dev.txt; this helper
fails with a clear hint if it is missing rather than guessing.
"""
import argparse
import sys

try:
    import yaml
except ImportError:  # pragma: no cover
    print(
        "PyYAML is required to read the inventory. "
        "Install the project tooling with: pip install -r requirements-dev.txt",
        file=sys.stderr,
    )
    sys.exit(2)


def load(path):
    with open(path, encoding="utf-8") as handle:
        document = yaml.safe_load(handle) or {}
    if not isinstance(document, dict):
        raise SystemExit(f"inventory must be a mapping: {path}")
    return document


def hosts(document, section):
    entries = document.get(section, {})
    if not isinstance(entries, dict):
        raise SystemExit(f"inventory section must be a mapping: {section}")
    return entries


def require_app(document, host):
    app = hosts(document, "apps").get(host)
    if not app:
        raise SystemExit(f"application node is not in inventory: {host}")
    return app


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--inventory", required=True)
    subparsers = parser.add_subparsers(dest="command", required=True)

    def add(name):
        sub = subparsers.add_parser(name)
        return sub

    add("public-domain")
    add("data-bind-address")
    add("obs-bind-address")
    add("admin-hosts")
    add("monitoring-hosts")
    add("list-apps")
    add("data-hosts")
    add("obs-hosts")

    sub = add("app-field")
    sub.add_argument("host")
    sub.add_argument("field")

    sub = add("haproxy-host")

    sub = add("slot")
    sub.add_argument("host")
    sub.add_argument("slot")

    sub = add("app-exists")
    sub.add_argument("host")

    sub = add("set-active-slot")
    sub.add_argument("host")
    sub.add_argument("slot")

    args = parser.parse_args()
    document = load(args.inventory)

    if args.command == "public-domain":
        print(document.get("public_domain", ""))
    elif args.command == "data-bind-address":
        print(document.get("data_bind_address", ""))
    elif args.command == "obs-bind-address":
        print(document.get("obs_bind_address", ""))
    elif args.command == "admin-hosts":
        for host in document.get("admin_hosts", []):
            print(host)
    elif args.command == "monitoring-hosts":
        for host in document.get("monitoring_hosts", []):
            print(host)
    elif args.command == "list-apps":
        for name, app in hosts(document, "apps").items():
            print(f"{name} {app.get('egress_ip', '')} {app.get('ssh', '')}")
    elif args.command == "data-hosts":
        for name, entry in hosts(document, "data").items():
            print(f"{name} {entry.get('egress_ip', '')} {entry.get('ssh', '')}")
    elif args.command == "obs-hosts":
        for name, entry in hosts(document, "observability").items():
            print(f"{name} {entry.get('egress_ip', '')} {entry.get('ssh', '')}")
    elif args.command == "haproxy-host":
        for name, app in hosts(document, "apps").items():
            if app.get("haproxy"):
                print(name)
                return
        print("")
    elif args.command == "app-exists":
        print("yes" if args.host in hosts(document, "apps") else "no")
    elif args.command == "app-field":
        app = require_app(document, args.host)
        value = app.get(args.field, "")
        if isinstance(value, bool):
            print("true" if value else "false")
        else:
            print(value)
    elif args.command == "slot":
        app = require_app(document, args.host)
        entry = app.get(args.slot)
        if not entry:
            raise SystemExit(f"slot is not in inventory: {args.slot}")
        print(f"{entry.get('api_port', '')} {entry.get('workers_port', '')}")
    elif args.command == "set-active-slot":
        app = require_app(document, args.host)
        if args.slot not in ("blue", "green"):
            raise SystemExit(f"slot must be blue or green: {args.slot}")
        if args.slot not in app:
            raise SystemExit(f"slot is not in inventory: {args.slot}")
        app["active_slot"] = args.slot
        with open(args.inventory, "w", encoding="utf-8") as handle:
            yaml.safe_dump(document, handle, sort_keys=False, default_flow_style=False)


if __name__ == "__main__":
    main()
