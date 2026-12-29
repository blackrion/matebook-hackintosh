#!/bin/bash
# SPDX-License-Identifier: MIT
# Install or remove local Git pre-commit (<0.4s anti-drift + AST) and pre-push (native --gate) hooks.
set -euo pipefail

HOOK_DIR=$(git rev-parse --git-path hooks)
PRE_COMMIT="${HOOK_DIR}/pre-commit"
PRE_PUSH="${HOOK_DIR}/pre-push"
COMMIT_MARKER="# hacktion-pre-commit-hook-v1"
PUSH_MARKER="# hacktion-pre-push-hook-v1"

if [ "${1:-}" = "--uninstall" ]; then
  for pair in "$PRE_COMMIT:$COMMIT_MARKER" "$PRE_PUSH:$PUSH_MARKER"; do
    path="${pair%%:*}"
    marker="${pair#*:}"
    if [ -f "$path" ] && grep -qF "$marker" "$path"; then
      rm -f "$path"
      echo "Removed hacktion hook: $path"
    fi
  done
  exit 0
fi

mkdir -p "$HOOK_DIR"
for pair in "$PRE_COMMIT:$COMMIT_MARKER" "$PRE_PUSH:$PUSH_MARKER"; do
  path="${pair%%:*}"
  marker="${pair#*:}"
  if [ -f "$path" ] && ! grep -qF "$marker" "$path"; then
    echo "STOP: existing custom hook at $path (not overwriting)." >&2
    exit 1
  fi
done

cat > "$PRE_COMMIT" <<'EOF'
#!/bin/bash
# hacktion-pre-commit-hook-v1
# Fast (<0.4s) pre-commit guardrail: staged whitespace + anti-drift/anti-fake-test + AST lint.
set -euo pipefail

if [ "${HACKTION_SKIP_HOOK:-0}" = "1" ]; then
  echo "[pre-commit] skipped (HACKTION_SKIP_HOOK=1)"
  exit 0
fi

REPO_ROOT=$(git rev-parse --show-toplevel)
cd "$REPO_ROOT"
export PATH="$HOME/.local/bin:$PATH"

git diff --cached --check
python3 -B scripts/check_anti_drift.py
python3 -B scripts/run_native_ast_lint.py --strict
EOF
chmod 0755 "$PRE_COMMIT"

cat > "$PRE_PUSH" <<'EOF'
#!/bin/bash
# hacktion-pre-push-hook-v1
# Pre-push guardrail: whitespace check + native --gate + incremental board/platform tests.
set -euo pipefail

if [ "${HACKTION_SKIP_HOOK:-0}" = "1" ]; then
  echo "[pre-push] skipped (HACKTION_SKIP_HOOK=1)"
  exit 0
fi

REPO_ROOT=$(git rev-parse --show-toplevel)
cd "$REPO_ROOT"
export PATH="$HOME/.local/bin:$PATH"

git diff --check

if [ -x "./hacktion" ]; then
  if ! ./hacktion native --gate || ! ./hacktion test --changed; then
    echo "[pre-push] failed; fix issues or bypass once with HACKTION_SKIP_HOOK=1 git push" >&2
    exit 1
  fi
fi
EOF
chmod 0755 "$PRE_PUSH"

echo "Installed pre-commit -> $PRE_COMMIT"
echo "Installed pre-push   -> $PRE_PUSH"
