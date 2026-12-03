#!/bin/sh
set -eu
project_dir="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
test_dir="$(mktemp -d "${TMPDIR:-/tmp}/c152-ui-test.XXXXXX")"
trap 'rm -rf "$test_dir"' EXIT
c++ -std=c++11 -Wall -Wextra -Werror \
  -I "$project_dir/src" \
  "$project_dir/tests/test_ui_logic.cpp" \
  -o "$test_dir/test_ui_logic"
"$test_dir/test_ui_logic"
echo "UI logic assertions passed"
