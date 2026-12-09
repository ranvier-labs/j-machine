#!/usr/bin/env bash
# Shared shell helpers for web/ build and test scripts.

resolve_node() {
  local candidates=()
  if [[ -n "${NODE:-}" ]]; then
    candidates+=("$NODE")
  fi
  if command -v node >/dev/null 2>&1; then
    candidates+=("$(command -v node)")
  fi
  candidates+=(
    /opt/homebrew/bin/node
    /usr/local/bin/node
    "${HOME:-}/.local/share/vite-plus/bin/node"
  )

  local candidate major
  for candidate in "${candidates[@]}"; do
    [[ -n "$candidate" && -x "$candidate" ]] || continue
    major="$("$candidate" -p 'Number(process.versions.node.split(".")[0])' 2>/dev/null || echo 0)"
    if [[ "$major" =~ ^[0-9]+$ ]] && [[ "$major" -ge 20 ]]; then
      printf '%s\n' "$candidate"
      return 0
    fi
  done

  echo "Node.js >= 20 is required (set NODE=/path/to/node)." >&2
  return 1
}
