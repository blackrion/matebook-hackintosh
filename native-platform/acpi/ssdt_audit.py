# SPDX-License-Identifier: MIT
"""Static namespace audit for the FLMH ASL subset, without loading AML."""
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from scripts.ledger import ACPI, rules

# Keep literals opaque. Brace nesting includes If, Package and resource blocks.
TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|[{}(),]|'
                   r'0[xX][\da-fA-F]+|\d+|[\\^]*[A-Za-z_][\w.]*|\\', re.S)
BLOCK = {"Scope", "Device", "Method", "Processor"}
DECL = BLOCK | {"Name", "OperationRegion", "External", "Field"}


def resolve(scope, name):
    if name.startswith("\\"):
        scope, name = "", name[1:]
    while name.startswith("^"):
        scope, name = scope.rpartition(".")[0], name[1:]
    # ASL NameSeg is right-padded with underscores in AML.
    return ".".join(filter(None, [scope] + [s.upper().ljust(4, "_") for s in name.split(".") if s]))


def parse(source, *, integers=None):
    tokens = [t for t in TOKEN.findall(source) if not t.startswith("/")]
    stack = [("", "")]
    pending = None
    definitions, external, scopes, osi, uses = {}, {}, [], [], set()
    for i, token in enumerate(tokens):
        scope, kind = stack[-1]
        if token == "{":
            stack.append(pending or (scope, ""))
            pending = None
        elif token == "}":
            stack.pop()
        elif token in DECL and tokens[i+1] == "(":
            name = tokens[i+2]
            symbol = resolve(scope, name)
            if (integers is not None and token == "Name" and tokens[i+3] == ","
                    and tokens[i+5] == ")" and re.fullmatch(r"0[xX][0-9a-fA-F]+|[0-9]+", tokens[i+4])):
                integers[symbol] = int(tokens[i+4], 0)
            if token == "External":
                external[symbol] = tokens[i+4]
            elif token == "Scope":
                scopes.append(symbol)
            elif token == "Field":
                pending = (scope, "Field")
                uses.add(symbol)
            else:
                definitions[symbol] = token
            if token in BLOCK:
                pending = (symbol, token)
        elif token == "_OSI":
            osi.append(dict(owner=scope, argument=tokens[i+2].strip('"')))
        elif kind == "Field" and re.fullmatch(r"[A-Z_]\w{0,3}", token) and tokens[i+1] == ",":
            definitions[resolve(scope, token)] = "FieldUnit"
        elif token.startswith(("\\", "^")) and tokens[i-2] not in DECL:
            uses.add(resolve(scope, token))
    if len(stack) != 1:
        raise ValueError("unbalanced ASL")
    return dict(definitions=definitions, external=external, scopes=scopes, osi=osi,
                references=sorted(uses), wake_and_dsm=sorted(
                    k for k in definitions if k.split(".")[-1] in {"_DSM", "_PRW", "PRW0"}))


def graph(tables):
    owners = defaultdict(list)
    for path, table in tables.items():
        for symbol in table["definitions"]:
            owners[symbol].append(path)
    edges = []
    for path, table in tables.items():
        symbols = set(table["external"]) | set(table["scopes"]) | set(table["references"])
        for symbol in sorted(symbols):
            for owner in owners.get(symbol, []):
                if path != owner:
                    edges.append(dict(consumer=path, provider=owner, symbol=symbol))
        table["outside_set"] = sorted(symbols - owners.keys() - {""})
    return edges, {k: v for k, v in owners.items() if len(v) > 1}


def compile_table(compiler, path):
    if not compiler:
        return dict(status="SKIPPED")
    with tempfile.TemporaryDirectory() as tmp:
        result = subprocess.run([compiler, "-p", "table", str(path.resolve())], cwd=tmp, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=30, text=True)
        aml = Path(tmp)/"table.aml"
        if result.returncode or not aml.is_file():
            return dict(status="FAIL", log=result.stdout)
        return dict(status="PASS", log=result.stdout, sha256=hashlib.sha256(aml.read_bytes()).hexdigest())


def audit():
    mapping = rules()
    compiler = shutil.which("iasl")
    tables = {}
    for path in sorted(ACPI.rglob("SSDT-*.dsl")):
        key = path.relative_to(ACPI).as_posix()
        tables[key] = dict(parse(path.read_text()), group=mapping.get(key, ("?",))[0],
                           iasl=compile_table(compiler, path))
    edges, duplicates = graph(tables)
    counts = Counter(t["group"] for t in tables.values())
    valid = (counts == {"B": 4, "C": 8} and not duplicates and
             set(tables) == {k for k in mapping if k.endswith(".dsl")} and
             all(t["iasl"]["status"] != "FAIL" for t in tables.values()))
    return dict(valid=valid, counts=counts, edges=edges, duplicates=duplicates, tables=tables)


if __name__ == "__main__":
    report = audit()
    print(json.dumps(report, indent=2))
    sys.exit(int(not report["valid"]))
