#!/bin/bash
# Install or remove the optional <2s local pre-push guardrail hook.
set -euo pipefail

REPO_ROOT=$(git rev-parse --show-toplevel)
HOOK_DIR=$(git rev-parse --git-path hooks)
HOOK_PATH="${HOOK_DIR}/pre-push"
MARKER="# hacktion-pre-push-hook-v1"

if [ "${1:-}" = "--uninstall" ]; then
  if [ -f "$HOOK_PATH" ] && grep -qF "$MARKER" "$HOOK_PATH"; then
    rm -f "$HOOK_PATH"
    echo "Removed hacktion pre-push hook: $HOOK_PATH"
  else
    echo "No hacktion pre-push hook installed at $HOOK_PATH"
  fi
  exit 0
fi

mkdir -p "$HOOK_DIR"
if [ -f "$HOOK_PATH" ] && ! grep -qF "$MARKER" "$HOOK_PATH"; then
  echo "STOP: existing custom hook at $HOOK_PATH (not overwriting)." >&2
  exit 1
fi

cat > "$HOOK_PATH" <<'EOF'
#!/bin/bash
# hacktion-pre-push-hook-v1
# Fast <2s pre-push guardrail: whitespace check + incremental host/python tests.
set -euo pipefail

if [ "${HACKTION_SKIP_HOOK:-0}" = "1" ]; then
  echo "[pre-push] skipped (HACKTION_SKIP_HOOK=1)"
  exit 0
fi

REPO_ROOT=$(git rev-parse --show-toplevel)
cd "$REPO_ROOT"

git diff --check

if [ -x "./hacktion" ]; then
  if ! ./hacktion test --changed; then
    echo "[pre-push] failed; fix issues or bypass once with HACKTION_SKIP_HOOK=1 git push" >&2
    exit 1
  fi
fi
EOF
chmod 0755 "$HOOK_PATH"
echo "Installed fast <2s pre-push hook -> $HOOK_PATH (bypass: HACKTION_SKIP_HOOK=1 git push)"
