#!/usr/bin/env bash
set -euo pipefail
AIPA_BIN=${1:?AIPA binary path required}
TMP_ROOT=$(mktemp -d)
trap 'rm -rf "$TMP_ROOT"' EXIT
PROJECT="$TMP_ROOT/project"
mkdir -p "$PROJECT"
cd "$PROJECT"
"$AIPA_BIN" init --name "Filesystem CLI Test" >/dev/null

"$AIPA_BIN" fs mkdir "src/generated/deep" --yes --root "$PROJECT" >"$TMP_ROOT/mkdir.log"
test -d "$PROJECT/src/generated/deep"

printf 'created by AIPA\n' | "$AIPA_BIN" fs create "src/generated/deep/hello.txt" --yes --root "$PROJECT" >"$TMP_ROOT/create.log"
grep -q 'created by AIPA' "$PROJECT/src/generated/deep/hello.txt"

"$AIPA_BIN" fs ls "src/generated/deep" --root "$PROJECT" >"$TMP_ROOT/ls.log"
grep -q 'hello.txt' "$TMP_ROOT/ls.log"

"$AIPA_BIN" fs read "src/generated/deep/hello.txt" --root "$PROJECT" >"$TMP_ROOT/read.log"
grep -q 'created by AIPA' "$TMP_ROOT/read.log"

if printf 'must not be applied\n' | "$AIPA_BIN" fs write "src/generated/deep/hello.txt" --root "$PROJECT" >"$TMP_ROOT/no-confirm.log" 2>&1; then
    echo "fs write unexpectedly succeeded without confirmation" >&2
    exit 1
fi
grep -q 'Non-interactive filesystem writes require explicit --yes' "$TMP_ROOT/no-confirm.log"
grep -q 'created by AIPA' "$PROJECT/src/generated/deep/hello.txt"

printf 'written by AIPA\n' | "$AIPA_BIN" fs write "src/generated/deep/hello.txt" --yes --root "$PROJECT" >"$TMP_ROOT/write.log"
grep -q 'written by AIPA' "$PROJECT/src/generated/deep/hello.txt"
grep -q 'Backup:' "$TMP_ROOT/write.log"

mkdir "$TMP_ROOT/outside"
ln -s "$TMP_ROOT/outside" "$PROJECT/unsafe-link"
if "$AIPA_BIN" fs ls unsafe-link --root "$PROJECT" >"$TMP_ROOT/symlink.log" 2>&1; then
    echo "fs ls unexpectedly traversed a symbolic link" >&2
    exit 1
fi

echo "AIPA fs CLI checks passed"
