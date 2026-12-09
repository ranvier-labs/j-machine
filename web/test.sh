#!/usr/bin/env bash
set -euo pipefail
if [[ -n "${BUILD_WORKSPACE_DIRECTORY:-}" ]]; then
  root="$BUILD_WORKSPACE_DIRECTORY"
else
  script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  root="$(cd "$script_dir/.." && pwd)"
fi
web="$root/web"
# shellcheck source=scripts/common.sh
source "$web/scripts/common.sh"

node_binary="$(resolve_node)"
PATH="$(dirname "$node_binary"):$PATH" npm --prefix "$web" test
"$node_binary" "$web/tests/compiler_mesh.mjs"
"$node_binary" "$web/tests/simulator_variants.mjs"
"$node_binary" "$web/tests/compiler_examples.mjs" "$@"
"$node_binary" "$web/tests/network_mesh.mjs"
