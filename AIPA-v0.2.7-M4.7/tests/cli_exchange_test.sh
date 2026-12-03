#!/usr/bin/env bash
set -euo pipefail

AIPA_BIN="$1"
TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/aipa-exchange-cli.XXXXXX")"
cleanup() { rm -rf "$TMP_ROOT"; }
trap cleanup EXIT

PROJECT="$TMP_ROOT/project"
mkdir -p "$PROJECT/src"
printf 'int main() {\n  return 0;\n}\n' > "$PROJECT/src/hello.cpp"

"$AIPA_BIN" init "$PROJECT" --name exchange-cli-test >/dev/null
# Regression: a valid project config can outlive a removed .aipa metadata tree.
# exchange init must recreate the known metadata directories safely.
rm -rf "$PROJECT/.aipa"
"$AIPA_BIN" exchange init --root "$PROJECT" >/dev/null
[ -d "$PROJECT/.aipa/index" ]
[ -d "$PROJECT/.aipa/exports" ]
[ -d "$PROJECT/.aipa/contexts" ]
# Initialization is repeatable and must not overwrite the workspace identity.
"$AIPA_BIN" exchange init --root "$PROJECT" >/dev/null
"$AIPA_BIN" exchange new --name cli-integration --root "$PROJECT" >/dev/null
"$AIPA_BIN" exchange prepare --preset overview --root "$PROJECT" >/dev/null

WORKSPACE="$PROJECT/.aipa/chat-exchange"
SESSION_ID="$(sed -n 's/.*"active_session_id": "\([^"]*\)".*/\1/p' "$WORKSPACE/workspace.json")"
PROJECT_ID="$(sed -n 's/.*"project_id": "\([^"]*\)".*/\1/p' "$WORKSPACE/workspace.json")"
PENDING="$WORKSPACE/sessions/$SESSION_ID/from-ai/pending"
PROCESSED="$WORKSPACE/sessions/$SESSION_ID/from-ai/processed"
CURRENT="$WORKSPACE/sessions/$SESSION_ID/to-ai/current"
HISTORY="$WORKSPACE/sessions/$SESSION_ID/to-ai/history"

[ -n "$SESSION_ID" ]
[ -n "$PROJECT_ID" ]
[ -f "$CURRENT/00-README.md" ]
[ -f "$CURRENT/aipa-instructions.md" ]
[ -f "$CURRENT/manifest.json" ]

# The CLI send path aggregates upload=true files from the current manifest,
# verifies their byte counts and SHA-256 values, and does not include manifest.json.
SEND_TEXT="$($AIPA_BIN exchange send --stdout --root "$PROJECT")"
grep -q 'AIPA project context' <<<"$SEND_TEXT"
grep -q 'AIPA file: 00-README.md' <<<"$SEND_TEXT"
grep -q 'AIPA file: aipa-instructions.md' <<<"$SEND_TEXT"
if grep -q 'AIPA file: manifest.json' <<<"$SEND_TEXT"; then
    echo "exchange send unexpectedly included local manifest metadata" >&2
    exit 1
fi

# Stub xclip so clipboard I/O can be covered without a desktop session.
FAKE_BIN="$TMP_ROOT/fakebin"
mkdir -p "$FAKE_BIN"
cat > "$FAKE_BIN/xclip" <<'EOF_CLIP'
#!/usr/bin/env bash
set -euo pipefail
if [[ " $* " == *" -o "* ]]; then
    cat "$AIPA_TEST_CLIPBOARD_IN"
else
    cat > "$AIPA_TEST_CLIPBOARD_OUT"
fi
EOF_CLIP
chmod +x "$FAKE_BIN/xclip"
PATH="$FAKE_BIN:$PATH" AIPA_TEST_CLIPBOARD_OUT="$TMP_ROOT/clipboard-out.md" \
    "$AIPA_BIN" exchange send --root "$PROJECT" > "$TMP_ROOT/send-clipboard.log"
[ -s "$TMP_ROOT/clipboard-out.md" ]
grep -q 'AIPA project context' "$TMP_ROOT/clipboard-out.md"

auto_request() {
    local filename="$1" id="$2" start_line="$3" end_line="$4"
    {
        printf '%s\n' 'Please inspect this code.' '' '```aipa-request' '{'
        printf '  "protocol": "AIPA/1",\n'
        printf '  "kind": "read",\n'
        printf '  "request_id": "%s",\n' "$id"
        printf '  "project_id": "%s",\n' "$PROJECT_ID"
        printf '  "files": [\n'
        printf '    {"path": "src/hello.cpp", "ranges": [{"start_line": %s, "end_line": %s}]}\n' "$start_line" "$end_line"
        printf '  ]\n'
        printf '%s\n' '}' '```'
    } > "$PENDING/$filename"
}

auto_request request-0001.md cli-read-0001 1 2
auto_request request-0002.md cli-read-0002 2 3

VALIDATION_OUTPUT="$("$AIPA_BIN" exchange validate --root "$PROJECT")"
grep -q '\[VALID\] request-0001.md' <<<"$VALIDATION_OUTPUT"
grep -q '\[VALID\] request-0002.md' <<<"$VALIDATION_OUTPUT"

if "$AIPA_BIN" exchange execute --root "$PROJECT" >"$TMP_ROOT/ambiguous.log" 2>&1; then
    echo "exchange execute unexpectedly selected one of multiple pending requests" >&2
    exit 1
fi
grep -q 'PENDING_REQUEST_AMBIGUOUS' "$TMP_ROOT/ambiguous.log"

"$AIPA_BIN" exchange execute request-0001.md --root "$PROJECT" >"$TMP_ROOT/execute.log"
grep -q 'Request ID: cli-read-0001' "$TMP_ROOT/execute.log"
[ -f "$PROCESSED/cli-read-0001.md" ]
[ -f "$CURRENT/summary.md" ]
[ -f "$CURRENT/response-001.md" ]
[ -f "$CURRENT/manifest.json" ]
[ -f "$HISTORY/turn-0001/00-README.md" ]
[ -f "$PENDING/request-0002.md" ]

SHOW_OUTPUT="$("$AIPA_BIN" exchange show cli-read-0001 --root "$PROJECT")"
grep -q 'Persisted read response:' <<<"$SHOW_OUTPUT"
STATUS_OUTPUT="$("$AIPA_BIN" exchange status --root "$PROJECT")"
grep -q 'Pending requests: 1' <<<"$STATUS_OUTPUT"
grep -q 'Current turn:     turn-0002' <<<"$STATUS_OUTPUT"

# The legacy M3 command remains usable and reuses the stored response for the
# byte-identical request instead of reopening source files.
LEGACY_OUTPUT="$("$AIPA_BIN" request execute "$PROCESSED/cli-read-0001.md" --root "$PROJECT")"
grep -q 'already executed' <<<"$LEGACY_OUTPUT"

# Context export and its instructions are still available outside exchange.
"$AIPA_BIN" context build --preset overview --include-instructions --root "$PROJECT" >/dev/null

# M4 patch requests use the same pending inbox and publish their apply result to to-ai/current.
printf 'int patch_target() {\n    return 2;\n}\n' > "$PROJECT/src/patch_target.cpp"
PATCH_SHA="$(sha256sum "$PROJECT/src/patch_target.cpp" | awk '{print $1}')"
cat > "$PENDING/patch-0001.md" <<EOF
\`\`\`aipa-patch
{
  "protocol": "AIPA/1",
  "kind": "patch",
  "patch_id": "cli-patch-0001",
  "project_id": "$PROJECT_ID",
  "summary": "Change test return value",
  "operations": [
    {
      "op": "replace",
      "path": "src/patch_target.cpp",
      "expected_sha256": "$PATCH_SHA",
      "expected_text": "return 2;",
      "replacement": "return 3;"
    }
  ]
}
\`\`\`
EOF
PATCH_VALIDATION="$("$AIPA_BIN" exchange patch validate patch-0001.md --root "$PROJECT")"
grep -q 'AIPA patch validation passed' <<<"$PATCH_VALIDATION"
PATCH_PREVIEW="$("$AIPA_BIN" exchange patch preview patch-0001.md --root "$PROJECT")"
grep -q 'return 3;' <<<"$PATCH_PREVIEW"
# Keep this check non-interactive even when CTest itself inherits a terminal.
if "$AIPA_BIN" patch apply "$PENDING/patch-0001.md" --root "$PROJECT" </dev/null >"$TMP_ROOT/no-confirm.log" 2>&1; then
    echo "patch apply unexpectedly modified files without explicit confirmation" >&2
    exit 1
fi
grep -q 'Non-interactive patch apply requires the explicit --yes option' "$TMP_ROOT/no-confirm.log"
if "$AIPA_BIN" patch apply "$PENDING/patch-0001.md" --allow-piped-confirmation --root "$PROJECT" </dev/null >"$TMP_ROOT/internal-confirm-flag.log" 2>&1; then
    echo "internal confirmation flag unexpectedly accepted outside Exchange" >&2
    exit 1
fi
grep -q 'reserved for the interactive Exchange approval flow' "$TMP_ROOT/internal-confirm-flag.log"
"$AIPA_BIN" exchange patch apply patch-0001.md --yes --root "$PROJECT" >"$TMP_ROOT/patch-apply.log"
grep -q 'AIPA patch applied successfully' "$TMP_ROOT/patch-apply.log"
grep -q 'return 3;' "$PROJECT/src/patch_target.cpp"
[ -f "$PROCESSED/cli-patch-0001.md" ]
[ -f "$CURRENT/apply-result.md" ]
[ -f "$CURRENT/preview.diff" ]
[ -f "$PROJECT/.aipa/backups/cli-patch-0001/0001.before" ]
PATCH_HISTORY="$("$AIPA_BIN" patch history --root "$PROJECT")"
grep -q 'cli-patch-0001' <<<"$PATCH_HISTORY"
RECOVERY="$("$AIPA_BIN" patch recover --root "$PROJECT")"
grep -q 'Transactions rolled back: 0' <<<"$RECOVERY"

# A .aipa symlink must not be followed while repairing a missing metadata tree.
SYMLINK_PROJECT="$TMP_ROOT/symlink-project"
mkdir -p "$SYMLINK_PROJECT"
"$AIPA_BIN" init "$SYMLINK_PROJECT" --name exchange-symlink-test >/dev/null
rm -rf "$SYMLINK_PROJECT/.aipa"
mkdir -p "$TMP_ROOT/external-metadata"
ln -s "$TMP_ROOT/external-metadata" "$SYMLINK_PROJECT/.aipa"
if "$AIPA_BIN" exchange init --root "$SYMLINK_PROJECT" >"$TMP_ROOT/symlink.log" 2>&1; then
    echo "exchange init unexpectedly followed a symlinked .aipa directory" >&2
    exit 1
fi
grep -q 'SYMLINK_NOT_ALLOWED' "$TMP_ROOT/symlink.log"


# --rerun must create a distinct attempt against the current source and keep
# the original immutable response intact.
RERUN_PID="$(grep -rhoP '"project_id"\s*:\s*"\K[^"]+' "$WORKSPACE/workspace.json" | head -1)"
printf '%s\n' '```aipa-request' > "$PROCESSED/cli-rerun-request.md"
printf "{\"protocol\":\"AIPA/1\",\"kind\":\"read\",\"request_id\":\"cli-rerun-0001\",\"project_id\":\"$RERUN_PID\",\"files\":[{\"path\":\"src/hello.cpp\",\"ranges\":[{\"start_line\":1,\"end_line\":2}]}]}\n" >> "$PROCESSED/cli-rerun-request.md"
printf '%s\n' '```' >> "$PROCESSED/cli-rerun-request.md"
"$AIPA_BIN" request execute "$PROCESSED/cli-rerun-request.md" --root "$PROJECT" >/dev/null
"$AIPA_BIN" request execute "$PROCESSED/cli-rerun-request.md" --root "$PROJECT" --rerun >"$TMP_ROOT/rerun.log"
grep -q 'AIPA read request completed.' "$TMP_ROOT/rerun.log"
grep -q 'Status:           SUCCESS' "$TMP_ROOT/rerun.log"
[ -d "$PROJECT/.aipa/responses/cli-rerun-0001" ]
RERUN_ATTEMPTS="$(find "$PROJECT/.aipa/responses" -maxdepth 1 -type d -name 'cli-rerun-0001-r*' -printf '%f\n' | wc -l)"
[ "$RERUN_ATTEMPTS" -ge 1 ]
# --rerun is execute-only.
if "$AIPA_BIN" request validate "$PROCESSED/cli-rerun-request.md" --rerun --root "$PROJECT" >"$TMP_ROOT/rerun-gate.log" 2>&1; then
    echo "request validate unexpectedly accepted --rerun" >&2
    exit 1
fi
grep -q 'only valid for request execute' "$TMP_ROOT/rerun-gate.log"

# Pasting a full AI response to stdin should extract the protocol block, save
# it to pending, auto-route the read request and execute it without manual MD editing.
cat > "$TMP_ROOT/read-response.md" <<EOF_READ
Gemini analysis text before the request.

\`\`\`aipa-request
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "cli-receive-read-001",
  "project_id": "$PROJECT_ID",
  "files": [{"path": "src/hello.cpp", "ranges": [{"start_line": 1, "end_line": 2}]}]
}
\`\`\`
EOF_READ
RECEIVE_READ_OUTPUT="$(cat "$TMP_ROOT/read-response.md" | "$AIPA_BIN" exchange receive --root "$PROJECT")"
grep -q 'Received AIPA READ request' <<<"$RECEIVE_READ_OUTPUT"
grep -q 'AIPA exchange request completed' <<<"$RECEIVE_READ_OUTPUT"
[ -f "$PROCESSED/cli-receive-read-001.md" ]
[ -f "$CURRENT/summary.md" ]
[ -f "$CURRENT/response-001.md" ]

# Clipboard receive uses the same bounded import/route path. A read request is
# auto-executed; the clipboard response does not need to be saved as a file.
cat > "$TMP_ROOT/clipboard-response.md" <<EOF_CLIP_RESPONSE
\`\`\`aipa-request
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "cli-receive-clipboard-001",
  "project_id": "$PROJECT_ID",
  "files": [{"path": "src/hello.cpp", "ranges": [{"start_line": 1, "end_line": 1}]}]
}
\`\`\`
EOF_CLIP_RESPONSE
PATH="$FAKE_BIN:$PATH" AIPA_TEST_CLIPBOARD_IN="$TMP_ROOT/clipboard-response.md" \
    "$AIPA_BIN" exchange receive --clipboard --root "$PROJECT" > "$TMP_ROOT/receive-clipboard.log"
grep -q 'Received AIPA READ request' "$TMP_ROOT/receive-clipboard.log"
[ -f "$PROCESSED/cli-receive-clipboard-001.md" ]

# Receiving a patch automatically validates and previews it but never writes
# project source until the user explicitly invokes the apply command.
printf 'int receive_patch_target() { return 2; }\n' > "$PROJECT/src/receive_patch.cpp"
RECEIVE_PATCH_SHA="$(sha256sum "$PROJECT/src/receive_patch.cpp" | awk '{print $1}')"
cat > "$TMP_ROOT/patch-response.md" <<EOF_PATCH
Gemini suggests a source change.

\`\`\`aipa-patch
{
  "protocol": "AIPA/1",
  "kind": "patch",
  "patch_id": "cli-receive-patch-001",
  "project_id": "$PROJECT_ID",
  "summary": "Patch through receive command",
  "operations": [{
    "op": "replace",
    "path": "src/receive_patch.cpp",
    "expected_sha256": "$RECEIVE_PATCH_SHA",
    "expected_text": "return 2;",
    "replacement": "return 4;"
  }]
}
\`\`\`
EOF_PATCH
RECEIVE_PATCH_OUTPUT="$(cat "$TMP_ROOT/patch-response.md" | "$AIPA_BIN" exchange receive --root "$PROJECT")"
grep -q 'Received AIPA PATCH request' <<<"$RECEIVE_PATCH_OUTPUT"
grep -q 'Patch was previewed only; project files were not modified' <<<"$RECEIVE_PATCH_OUTPUT"
grep -q 'return 4;' <<<"$RECEIVE_PATCH_OUTPUT"
grep -q 'return 2;' "$PROJECT/src/receive_patch.cpp"
RECEIVED_PATCH_FILE="$(sed -n 's/^Saved as: *//p' <<<"$RECEIVE_PATCH_OUTPUT" | xargs basename)"
"$AIPA_BIN" exchange patch apply "$RECEIVED_PATCH_FILE" --yes --root "$PROJECT" > "$TMP_ROOT/receive-patch-apply.log"
grep -q 'AIPA patch applied successfully' "$TMP_ROOT/receive-patch-apply.log"
grep -q 'return 4;' "$PROJECT/src/receive_patch.cpp"
[ -f "$PROCESSED/cli-receive-patch-001.md" ]

# --validate-only imports and validates a read request but never executes it.
cat > "$TMP_ROOT/validate-only-response.md" <<EOF_VALIDATE_ONLY
Gemini asks for a follow-up source read.

\`\`\`aipa-request
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "cli-receive-validate-only-001",
  "project_id": "$PROJECT_ID",
  "files": [{"path": "src/hello.cpp", "ranges": [{"start_line": 1, "end_line": 1}]}]
}
\`\`\`
EOF_VALIDATE_ONLY
VALIDATE_ONLY_OUTPUT="$(cat "$TMP_ROOT/validate-only-response.md" | "$AIPA_BIN" exchange receive --validate-only --root "$PROJECT")"
grep -q 'Request imported and validated without execution' <<<"$VALIDATE_ONLY_OUTPUT"
VALIDATE_ONLY_FILE="$(sed -n 's/^Saved as: *//p' <<<"$VALIDATE_ONLY_OUTPUT" | xargs basename)"
[ -f "$PENDING/$VALIDATE_ONLY_FILE" ]
[ ! -f "$PROCESSED/cli-receive-validate-only-001.md" ]
[ ! -d "$PROJECT/.aipa/responses/cli-receive-validate-only-001" ]

# Mixed read and patch blocks are rejected and must not create a pending file.
cat > "$TMP_ROOT/mixed-response.md" <<EOF_MIXED
\`\`\`aipa-request
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "cli-mixed-read-001",
  "project_id": "$PROJECT_ID",
  "files": [{"path": "src/hello.cpp", "ranges": [{"start_line": 1, "end_line": 1}]}]
}
\`\`\`

\`\`\`aipa-patch
{
  "protocol": "AIPA/1",
  "kind": "patch",
  "patch_id": "cli-mixed-patch-001",
  "project_id": "$PROJECT_ID",
  "summary": "Must not be imported",
  "operations": [{
    "op": "replace",
    "path": "src/hello.cpp",
    "expected_sha256": "0000000000000000000000000000000000000000000000000000000000000000",
    "expected_text": "return 0;",
    "replacement": "return 9;"
  }]
}
\`\`\`
EOF_MIXED
PENDING_BEFORE_MIXED="$(find "$PENDING" -maxdepth 1 -type f -name '*.md' | wc -l)"
if cat "$TMP_ROOT/mixed-response.md" | "$AIPA_BIN" exchange receive --root "$PROJECT" >"$TMP_ROOT/mixed.log" 2>&1; then
    echo "exchange receive unexpectedly accepted a mixed read/patch response" >&2
    exit 1
fi
grep -q 'both aipa-request and aipa-patch blocks' "$TMP_ROOT/mixed.log"
PENDING_AFTER_MIXED="$(find "$PENDING" -maxdepth 1 -type f -name '*.md' | wc -l)"
[ "$PENDING_BEFORE_MIXED" = "$PENDING_AFTER_MIXED" ]

# The complete raw model response is bounded before protocol parsing/import.
PENDING_BEFORE_OVERSIZE="$(find "$PENDING" -maxdepth 1 -type f -name '*.md' | wc -l)"
if head -c 1048577 /dev/zero | "$AIPA_BIN" exchange receive --root "$PROJECT" >"$TMP_ROOT/oversize.log" 2>&1; then
    echo "exchange receive unexpectedly accepted an oversized response" >&2
    exit 1
fi
grep -q 'Pasted AI response exceeds exchange.max_incoming_bytes' "$TMP_ROOT/oversize.log"
PENDING_AFTER_OVERSIZE="$(find "$PENDING" -maxdepth 1 -type f -name '*.md' | wc -l)"
[ "$PENDING_BEFORE_OVERSIZE" = "$PENDING_AFTER_OVERSIZE" ]

echo "AIPA exchange CLI integration passed."
