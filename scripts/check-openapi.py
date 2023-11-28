#!/usr/bin/env python3
import argparse
import shutil
import sys
from pathlib import Path

import yaml
from openapi_spec_validator import validate

METHODS = {"get", "post", "put", "patch", "delete", "options", "head", "trace"}


def load(path):
    with Path(path).open(encoding="utf-8") as stream:
        document = yaml.safe_load(stream)
    validate(document)
    return document


def resolved(schema, root):
    if isinstance(schema, dict) and "$ref" in schema:
        value = root
        for part in schema["$ref"].removeprefix("#/").split("/"):
            value = value[part.replace("~1", "/").replace("~0", "~")]
        return value
    return schema


def schema_changes(old, new, root_old, root_new, location, response=False):
    old = resolved(old or {}, root_old)
    new = resolved(new or {}, root_new)
    changes = []
    if old.get("type") != new.get("type") and old.get("type") is not None:
        changes.append(f"{location}: type changed")
    old_enum = old.get("enum")
    new_enum = new.get("enum")
    if not response and new_enum is not None and (old_enum is None or not set(old_enum).issubset(set(new_enum))):
        changes.append(f"{location}: enum values removed")
    if response and old_enum is not None and (new_enum is None or not set(new_enum).issubset(set(old_enum))):
        changes.append(f"{location}: response enum widened")
    for name, direction in (("minimum", 1), ("exclusiveMinimum", 1), ("minLength", 1),
                            ("minItems", 1), ("maximum", -1), ("exclusiveMaximum", -1),
                            ("maxLength", -1), ("maxItems", -1)):
        if name in old and name in new:
            if (not response and (direction == 1 and new[name] > old[name] or direction == -1 and new[name] < old[name])) or (response and (direction == 1 and new[name] < old[name] or direction == -1 and new[name] > old[name])):
                changes.append(f"{location}: {name} tightened")
        elif (response and name in old) or (not response and name in new):
            changes.append(f"{location}: {name} removed")
    old_required = set(old.get("required", []))
    new_required = set(new.get("required", []))
    if (response and not old_required.issubset(new_required)) or (not response and not new_required.issubset(old_required)):
        changes.append(f"{location}: required properties changed")
    old_properties = old.get("properties", {})
    new_properties = new.get("properties", {})
    for name, old_property in old_properties.items():
        if name not in new_properties:
            if (response and name in old_required) or (not response and new.get("additionalProperties") is False):
                changes.append(f"{location}/{name}: property removed")
        else:
            changes.extend(schema_changes(old_property, new_properties[name], root_old, root_new,
                                          f"{location}/{name}", response))
    if not response and old.get("additionalProperties", True) is not False and new.get("additionalProperties") is False:
        changes.append(f"{location}: additional properties forbidden")
    if "items" in old:
        if "items" not in new:
            changes.append(f"{location}: array items schema removed")
        else:
            changes.extend(schema_changes(old["items"], new["items"], root_old, root_new,
                                          f"{location}/items", response))
    return changes


def breaking_changes(old, new):
    changes = []
    for path, old_item in old.get("paths", {}).items():
        if path not in new.get("paths", {}):
            changes.append(f"{path}: path removed")
            continue
        new_item = new["paths"][path]
        for method in METHODS.intersection(old_item):
            if method not in new_item:
                changes.append(f"{method.upper()} {path}: operation removed")
                continue
            old_operation = old_item[method]
            new_operation = new_item[method]
            old_parameters = {}
            for item in old_operation.get("parameters", []):
                item = resolved(item, old)
                old_parameters[(item["name"], item["in"])] = item
            for item in new_operation.get("parameters", []):
                if "$ref" in item:
                    item = resolved(item, new)
                key = (item["name"], item["in"])
                if item.get("required", False) and not old_parameters.get(key, {}).get("required", False):
                    changes.append(f"{method.upper()} {path}: required parameter {key[0]} added")
            old_body = old_operation.get("requestBody")
            new_body = new_operation.get("requestBody")
            if new_body and new_body.get("required", False) and not (old_body and old_body.get("required", False)):
                changes.append(f"{method.upper()} {path}: required request body added")
            if old_body:
                if not new_body:
                    changes.append(f"{method.upper()} {path}: request body removed")
                else:
                    old_content = old_body.get("content", {})
                    new_content = new_body.get("content", {})
                    for media, definition in old_content.items():
                        if media not in new_content:
                            changes.append(f"{method.upper()} {path}: request media {media} removed")
                        else:
                            changes.extend(schema_changes(definition.get("schema"),
                                                          new_content[media].get("schema"), old, new,
                                                          f"{method.upper()} {path} request {media}"))
            for status, response in old_operation.get("responses", {}).items():
                if status not in new_operation.get("responses", {}):
                    changes.append(f"{method.upper()} {path}: response {status} removed")
                    continue
                old_response = resolved(response, old)
                new_response = resolved(new_operation["responses"][status], new)
                for media, definition in old_response.get("content", {}).items():
                    if media not in new_response.get("content", {}):
                        changes.append(f"{method.upper()} {path}: response {status} media {media} removed")
                    else:
                        changes.extend(schema_changes(definition.get("schema"),
                            new_response["content"][media].get("schema"), old, new,
                            f"{method.upper()} {path} response {status} {media}", True))
    return changes


def publish(spec_path, destination):
    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(spec_path, destination / "openapi-v1.yaml")
    (destination / "index.html").write_text("""<!doctype html>
<html><head><meta charset="utf-8"><title>Jazebeh API</title>
<link rel="stylesheet" href="https://unpkg.com/swagger-ui-dist@5.18.2/swagger-ui.css"></head>
<body><div id="swagger-ui"></div>
<script src="https://unpkg.com/swagger-ui-dist@5.18.2/swagger-ui-bundle.js"></script>
<script>window.onload=()=>SwaggerUIBundle({url:'./openapi-v1.yaml',dom_id:'#swagger-ui',deepLinking:true});</script>
</body></html>""", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    subcommands = parser.add_subparsers(dest="command", required=True)
    validate_parser = subcommands.add_parser("validate")
    validate_parser.add_argument("spec")
    breaking_parser = subcommands.add_parser("breaking")
    breaking_parser.add_argument("old")
    breaking_parser.add_argument("new")
    swagger_parser = subcommands.add_parser("swagger")
    swagger_parser.add_argument("spec")
    swagger_parser.add_argument("destination")
    args = parser.parse_args()
    if args.command == "validate":
        load(args.spec)
        print(f"valid OpenAPI document: {args.spec}")
    elif args.command == "breaking":
        changes = breaking_changes(load(args.old), load(args.new))
        if changes:
            print("breaking OpenAPI changes detected:", file=sys.stderr)
            for change in changes:
                print(f"- {change}", file=sys.stderr)
            raise SystemExit(1)
        print("no detected breaking OpenAPI changes")
    else:
        load(args.spec)
        publish(args.spec, args.destination)


if __name__ == "__main__":
    main()
