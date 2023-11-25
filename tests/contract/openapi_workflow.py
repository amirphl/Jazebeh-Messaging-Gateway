#!/usr/bin/env python3
import copy
from pathlib import Path
import runpy
import re
import tempfile

ROOT = Path(__file__).resolve().parents[2]
checker = runpy.run_path(str(ROOT / "scripts/check-openapi.py"))
spec = checker["load"](ROOT / "openapi/openapi-v1.yaml")
source = (ROOT / "src/entrypoints/http_server.cpp").read_text()
implemented = {match.groups() for match in re.finditer(
    r'register_protected\(\s*"([^"]+)",\s*drogon::(?:Get|Post),\s*"([^"]+)"', source)}
documented = {("/v1" + path, operation["x-required-scopes"][0])
              for path, item in spec["paths"].items()
              for method, operation in item.items() if method in {"get", "post"}}
assert implemented == documented, (implemented, documented)
assert checker["breaking_changes"](spec, copy.deepcopy(spec)) == []
removed = copy.deepcopy(spec)
del removed["paths"]["/messages"]
assert any("path removed" in change for change in checker["breaking_changes"](spec, removed))
tightened = copy.deepcopy(spec)
tightened["components"]["schemas"]["SendMessageRequest"]["properties"]["body"]["maxLength"] = 899
assert any("maxLength tightened" in change
           for change in checker["breaking_changes"](spec, tightened))
with tempfile.TemporaryDirectory() as directory:
    checker["publish"](ROOT / "openapi/openapi-v1.yaml", directory)
    assert (Path(directory) / "openapi-v1.yaml").read_bytes() == (ROOT / "openapi/openapi-v1.yaml").read_bytes()
    assert "./openapi-v1.yaml" in (Path(directory) / "index.html").read_text()
print("OpenAPI compatibility detector and exact-spec Swagger publication passed")
