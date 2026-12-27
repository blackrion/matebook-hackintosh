# SPDX-License-Identifier: MIT
"""Strict validator for the keywords used by schema_v1.json."""
import json
import math
from pathlib import Path

SCHEMA = json.loads(Path(__file__).with_name("schema_v1.json").read_text())
TYPES = {str: "string", int: "integer", float: "number", dict: "object",
         list: "array", type(None): "null", bool: "boolean"}


def validate(value, rule=SCHEMA, path="$"):
    if "$ref" in rule:
        rule = SCHEMA["$defs"][rule["$ref"].split("/")[-1]]
    kind = TYPES[type(value)]
    allowed = rule["type"]
    if isinstance(allowed, str):
        allowed = [allowed]
    if kind not in allowed and not (kind == "integer" and "number" in allowed):
        raise ValueError(path + " expected " + str(allowed))
    if "const" in rule and value != rule["const"]:
        raise ValueError(path + " unsupported version")
    if kind == "number" and not math.isfinite(value):
        raise ValueError(path + " non-finite")
    if kind == "object":
        props = rule.get("properties", {})
        missing = set(rule.get("required", [])) - value.keys()
        if missing:
            raise ValueError(path + " missing " + str(sorted(missing)))
        for key, item in value.items():
            child = props.get(key, rule["additionalProperties"])
            if child is False:
                raise ValueError(path + " unknown " + key)
            validate(item, child, path + "." + key)
    if rule is SCHEMA["$defs"]["ranges"]["items"] and not 0 <= value["minimum"] <= value["maximum"]:
        raise ValueError(path + " invalid HAL range")
    if kind == "array":
        for index, item in enumerate(value):
            validate(item, rule["items"], f"{path}[{index}]")


def load(path):
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    validate(data)
    return data
