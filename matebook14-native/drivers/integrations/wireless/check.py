import hashlib, json, sys
from pathlib import Path

p = Path(sys.argv[1])
expected = json.loads(
    Path(__file__).resolve().parents[1].joinpath("dependencies.lock.json").read_text()
)["firmware"]
if hashlib.sha256(p.read_bytes()).hexdigest() != expected.get(p.name):
    sys.exit("API83 mismatch")
print("API83 SHA256 OK")
