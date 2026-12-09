#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ -f "$script_dir/common.sh" ]]; then
  web_dir="$(cd "$script_dir/.." && pwd)"
else
  web_dir="$script_dir"
fi
# shellcheck source=common.sh
source "$web_dir/scripts/common.sh"

node_binary="$(resolve_node)"
exec "$node_binary" --test \
  "$web_dir/tests/workspace.test.mjs" \
  "$web_dir/tests/keyboard.test.mjs" \
  "$web_dir/tests/documentation.test.mjs" \
  "$web_dir/tests/parts.test.mjs" \
  "$web_dir/tests/workbench_fixes.test.mjs"
