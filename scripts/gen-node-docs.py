#!/usr/bin/env python3
"""sutra node-types | python3 scripts/gen-node-docs.py > docs/nodes.md

Core node reference from the registry's schemas. Manifest nodes are in docs/integrations.md.
"""
import json
import sys

# Sections of workflow-format.md that explain a node's behaviour.
MORE = {
    "scheduleTrigger": "scheduletrigger-parameters",
    "webhookTrigger": "webhooktrigger-parameters",
    "respondToWebhook": "respondtowebhook-parameters",
    "httpRequest": "httprequest-parameters",
    "executeCommand": "executecommand-parameters",
    "code": "code-parameters",
    "switch": "output-ports",
    "merge": "output-ports",
    "if": "output-ports",
}


def kind(s):
    if not s:
        return "any"
    if "enum" in s:
        return " \\| ".join(f"`{json.dumps(v)}`" for v in s["enum"])
    t = s.get("type", "any")
    if isinstance(t, list):
        t = " \\| ".join(t)
    if t == "array" and "items" in s:
        return f"array of {kind(s['items'])}"
    if t == "object" and s.get("properties"):
        return "object {" + ", ".join(f"`{k}`" for k in s["properties"]) + "}"
    return t


def page(types):
    out = [
        "# Node reference",
        "",
        "Generated from the node registry by `sutra node-types | python3 scripts/gen-node-docs.py`;"
        " do not edit by hand. Integration nodes (GitHub, Slack, …) are in"
        " [integrations.md](integrations.md); the common node fields and expressions are in"
        " [workflow-format.md](workflow-format.md).",
        "",
        "| Node | Trigger | Inputs | Output ports |",
        "|---|---|---|---|",
    ]
    core = [t for t in types if t["source"] == "builtin"]
    for t in core:
        ins = "any number" if t["inputs"] < 0 else t["inputs"]
        ports = ", ".join(f"`{p}`" for p in t["outputs"]) + (", `case_0` … `case_N`" if t["casePorts"] else "")
        out.append(f"| [`{t['type']}`](#{t['type'].lower()}) | {'yes' if t['trigger'] else ''} | {ins} | {ports} |")
    for t in core:
        out += ["", f"## {t['type']}", ""]
        props = t["parameters"].get("properties", {})
        req = set(t["parameters"].get("required", []))
        if props:
            out += ["| Parameter | Type | Required |", "|---|---|---|"]
            out += [f"| `{k}` | {kind(v)} | {'yes' if k in req else ''} |" for k, v in props.items()]
        elif req:
            out.append("Required parameters: " + ", ".join(f"`{k}`" for k in sorted(req)) + ".")
        else:
            out.append("No parameters.")
        if t["type"] in MORE:
            out += ["", f"Behaviour: [workflow-format.md](workflow-format.md#{MORE[t['type']]})."]
    return "\n".join(out) + "\n"


if __name__ == "__main__":
    sys.stdout.write(page(json.load(sys.stdin)))
