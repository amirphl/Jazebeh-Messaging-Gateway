#!/usr/bin/env python3
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]

compose = (ROOT / "deploy/compose/production.yml").read_text()
assert "${JAZEBEH_PUBLIC_BIND_ADDRESS:-0.0.0.0}:${JAZEBEH_PUBLIC_PORT:-8443}:8443" in compose
assert ":80:" not in compose
assert ":443:" not in compose

haproxy = (ROOT / "deploy/haproxy-single.cfg").read_text()
assert "bind :8443 " in haproxy

openapi = (ROOT / "openapi/openapi-v1.yaml").read_text()
assert "https://api.jazebeh.ir:8443/v1" in openapi

example_config = (ROOT / "config/app.example.toml").read_text()
assert 'public_base_url = "https://api.jazebeh.ir:8443"' in example_config

release = (ROOT / "scripts/single-host-release.sh").read_text()
assert "--role admin --command migrate --config" in release
assert "--role admin --command migration-status --config" in release
assert "admin --role admin --command" not in release

implementation_order = (ROOT / "docs/implementation-order.md").read_text()
assert "The production file is pending implementation" not in implementation_order

readme = (ROOT / "README.md").read_text()
assert "One planned Compose file" not in readme

print("Single-host Phase 11-13 contract passed")
