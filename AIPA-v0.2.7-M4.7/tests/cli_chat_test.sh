#!/usr/bin/env bash
set -euo pipefail

AIPA_BIN="$1"
TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/aipa-chat-cli.XXXXXX")"
cleanup() { rm -rf "$TMP_ROOT"; }
trap cleanup EXIT

# In a directory with no AIPA project, bare `aipa` is a side-effect-free quick start.
NO_PROJECT_OUTPUT="$(cd "$TMP_ROOT" && "$AIPA_BIN")"
grep -q 'No AIPA project found' <<<"$NO_PROJECT_OUTPUT"
grep -q 'aipa init --chat' <<<"$NO_PROJECT_OUTPUT"
[ ! -e "$TMP_ROOT/aipa.toml" ]

PROJECT="$TMP_ROOT/new-project"
mkdir -p "$PROJECT/src"
cat > "$PROJECT/src/main.cpp" <<'SRC'
#include <iostream>
int main() {
    std::cout << "hello" << '\n';
    return 0;
}
SRC

# New-project path: run init from inside the target folder without positional arguments.
INIT_OUTPUT="$(cd "$PROJECT" && "$AIPA_BIN" init)"
grep -q 'AIPA project configuration created' <<<"$INIT_OUTPUT"
grep -q 'Initial project scan completed' <<<"$INIT_OUTPUT"
grep -q 'Initial AI context prepared' <<<"$INIT_OUTPUT"
grep -q 'Next:      aipa chat' <<<"$INIT_OUTPUT"
[ -f "$PROJECT/aipa.toml" ]
[ -f "$PROJECT/.aipa/index/project-index.json" ] || [ -f "$PROJECT/.aipa/index/index.json" ] || [ -d "$PROJECT/.aipa/index" ]
[ -f "$PROJECT/.aipa/chat-exchange/workspace.json" ]

# `aipa` with no subcommand resumes chat in an initialized project.
NO_ARG_CHAT_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/quit' | "$AIPA_BIN")"
grep -q 'AIPA Terminal Conversation' <<<"$NO_ARG_CHAT_OUTPUT"
grep -q 'Conversation saved. Goodbye.' <<<"$NO_ARG_CHAT_OUTPUT"

# One-command onboarding: init --chat creates the project and immediately enters the REPL.
CHAT_INIT_PROJECT="$TMP_ROOT/init-and-chat-project"
mkdir -p "$CHAT_INIT_PROJECT"
INIT_CHAT_OUTPUT="$(cd "$CHAT_INIT_PROJECT" && printf '%s\n' '/quit' | "$AIPA_BIN" init --name init-chat-test --chat)"
grep -q 'Initial project scan completed' <<<"$INIT_CHAT_OUTPUT"
grep -q 'Initial AI context prepared' <<<"$INIT_CHAT_OUTPUT"
grep -q 'AIPA Terminal Conversation' <<<"$INIT_CHAT_OUTPUT"
[ -f "$CHAT_INIT_PROJECT/aipa.toml" ]
[ -f "$CHAT_INIT_PROJECT/.aipa/chat-exchange/workspace.json" ]

# A truly empty project directory is also a valid first-run target.
EMPTY_PROJECT="$TMP_ROOT/empty-project"
mkdir -p "$EMPTY_PROJECT"
EMPTY_INIT_OUTPUT="$(cd "$EMPTY_PROJECT" && "$AIPA_BIN" init --name empty-project-test)"
grep -q 'Initial project scan completed' <<<"$EMPTY_INIT_OUTPUT"
grep -q 'Initial AI context prepared' <<<"$EMPTY_INIT_OUTPUT"
[ -f "$EMPTY_PROJECT/aipa.toml" ]
[ -f "$EMPTY_PROJECT/.aipa/chat-exchange/workspace.json" ]

WORKSPACE="$PROJECT/.aipa/chat-exchange"
SESSION_ID="$(sed -n 's/.*"active_session_id": "\([^"]*\)".*/\1/p' "$WORKSPACE/workspace.json")"
PROJECT_ID="$(sed -n 's/.*"project_id": "\([^"]*\)".*/\1/p' "$WORKSPACE/workspace.json")"
SESSION="$WORKSPACE/sessions/$SESSION_ID"
[ -n "$SESSION_ID" ]
[ -n "$PROJECT_ID" ]
[ -f "$SESSION/to-ai/current/00-README.md" ]
[ -f "$SESSION/to-ai/current/aipa-instructions.md" ]

# Idempotent init rescans but preserves existing session identity and current bundle.
INIT_AGAIN="$(cd "$PROJECT" && "$AIPA_BIN" init)"
grep -q 'AIPA project already initialized' <<<"$INIT_AGAIN"
SESSION_ID_AGAIN="$(sed -n 's/.*"active_session_id": "\([^"]*\)".*/\1/p' "$WORKSPACE/workspace.json")"
[ "$SESSION_ID" = "$SESSION_ID_AGAIN" ]

# Natural-language lines become durable task notes; slash commands drive AIPA.
CHAT_OUTPUT="$(cd "$PROJECT" && printf '%s\n' \
    'Please add a small command-line calculator while preserving the existing executable.' \
    '/task goal Add a small calculator without changing the current executable contract.' \
    '/task constraint Keep the project on C++20 and avoid network dependencies.' \
    '/task decision Reuse the current CLI command dispatcher.' \
    '/task next Inspect parser and command registration.' \
    '/task verify Run Release and sanitizer tests.' \
    '/task status active' \
    '/checkpoint' '/checkpoint list' '/task goal Temporary state before restore.' \
    '/checkpoint' '/checkpoint restore checkpoint-000001' 'RESTORE checkpoint-000001' \
    '/integrity' '/archives' \
    '/status' '/notes' '/quit' | "$AIPA_BIN" chat)"
grep -q 'Terminal Conversation' <<<"$CHAT_OUTPUT"
grep -q 'Saved task note' <<<"$CHAT_OUTPUT"
grep -q 'AIPA exchange status' <<<"$CHAT_OUTPUT"
grep -q 'Checkpoint saved: checkpoint-000001' <<<"$CHAT_OUTPUT"
grep -q 'Task metadata restored as revision' <<<"$CHAT_OUTPUT"
grep -q 'Task state: valid' <<<"$CHAT_OUTPUT"
grep -q 'Please add a small command-line calculator' "$SESSION/session-context.md"
grep -q 'chat started' "$SESSION/conversation.md"
grep -q 'task note' "$SESSION/conversation.md"
grep -q 'task-state.json' <(find "$SESSION" -maxdepth 1 -type f -printf '%f\n')
[ -f "$SESSION/checkpoints/checkpoint-000001.json" ]
[ -f "$SESSION/checkpoints/checkpoint-000002.json" ]

# send includes the verified bundle, free-form notes, structured task state and recent conversation continuity.
SEND_TEXT="$(cd "$PROJECT" && "$AIPA_BIN" exchange send --stdout)"
grep -q 'AIPA project context' <<<"$SEND_TEXT"
grep -q 'Human task notes' <<<"$SEND_TEXT"
grep -q 'Please add a small command-line calculator' <<<"$SEND_TEXT"
grep -q 'Structured task state' <<<"$SEND_TEXT"
grep -q 'Add a small calculator without changing the current executable contract' <<<"$SEND_TEXT"
grep -q 'Recent conversation record' <<<"$SEND_TEXT"

# Clipboard stub verifies the short /go and /back aliases without requiring a desktop session.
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
GO_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/go Analyze the current project entry point and recommend the next source file to inspect.' '/quit' | PATH="$FAKE_BIN:$PATH" AIPA_TEST_CLIPBOARD_OUT="$TMP_ROOT/go-output.md" "$AIPA_BIN" chat)"
grep -qi 'copied to system clipboard' <<<"$GO_OUTPUT"
[ -s "$TMP_ROOT/go-output.md" ]
grep -q 'AIPA project context' "$TMP_ROOT/go-output.md"
grep -q 'Analyze the current project entry point and recommend the next source file to inspect' "$TMP_ROOT/go-output.md"
grep -q 'Task prompt saved and included in this handoff' <<<"$GO_OUTPUT"
grep -q 'recommend the next source file to inspect' "$SESSION/session-context.md"
printf '%s\n' 'Gemini follow-up analysis received via /back alias.' > "$TMP_ROOT/back-input.md"
BACK_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/back' '/quit' | PATH="$FAKE_BIN:$PATH" AIPA_TEST_CLIPBOARD_IN="$TMP_ROOT/back-input.md" "$AIPA_BIN" chat)"
grep -q 'Saved AI analysis to conversation.md' <<<"$BACK_OUTPUT"
grep -q 'Gemini follow-up analysis received via /back alias.' "$SESSION/conversation.md"

# Text-only AI analysis is persisted, but never imported or executed.
PROSE_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/back --paste' \
    'The project has a minimal main function. I recommend inspecting the build configuration next.' \
    ':end' '/quit' | "$AIPA_BIN" chat)"
grep -q 'Saved AI analysis to conversation.md' <<<"$PROSE_OUTPUT"
grep -q 'I recommend inspecting the build configuration next' "$SESSION/conversation.md"

# A structured aipa-plan response is imported into the active session as metadata only.
cat > "$TMP_ROOT/plan-response.txt" <<EOF_PLAN
Here is a small implementation sequence.

\`\`\`aipa-plan
{
  "protocol": "AIPA/1",
  "kind": "plan",
  "plan_id": "chat-plan-import-001",
  "project_id": "$PROJECT_ID",
  "summary": "Plan a safe feature implementation",
  "tasks": [
    {"key": "inspect", "title": "Inspect current architecture", "depends_on": [], "note": "Identify extension points"},
    {"key": "design", "title": "Design the implementation", "depends_on": ["inspect"]},
    {"key": "implement", "title": "Implement the feature", "depends_on": ["design"]}
  ]
}
\`\`\`
EOF_PLAN
PLAN_OUTPUT="$(cd "$PROJECT" && {
    printf '%s\n' '/back --paste'
    cat "$TMP_ROOT/plan-response.txt"
    printf '%s\n' ':end' '/plan' '/plan start task-00002' '/plan start task-00001' '/plan done task-00001' '/next' '/quit'
} | "$AIPA_BIN" chat 2>&1)"
grep -q 'Received AIPA PLAN proposal' <<<"$PLAN_OUTPUT"
grep -q 'Task plan imported into the active session' <<<"$PLAN_OUTPUT"
grep -q 'task-00001' <<<"$PLAN_OUTPUT"
grep -q 'Task dependencies are not complete' <<<"$PLAN_OUTPUT"
grep -q 'Next ready task: task-00002' <<<"$PLAN_OUTPUT"
[ -f "$SESSION/from-ai/processed/plan-chat-plan-import-001.md" ]
grep -q 'Structured task plan' <(cd "$PROJECT" && "$AIPA_BIN" exchange send --stdout)
grep -q 'Inspect current architecture' "$SESSION/task-plan.json"

# The low-level Exchange inbox routes aipa-plan through validate and execute as well.
cat > "$SESSION/from-ai/pending/exchange-plan-routing.md" <<EOF_EXCHANGE_PLAN
\`\`\`aipa-plan
{
  "protocol": "AIPA/1",
  "kind": "plan",
  "plan_id": "exchange-plan-routing-001",
  "project_id": "$PROJECT_ID",
  "summary": "Verify plan routing through Exchange commands",
  "tasks": [
    {"key": "inspect", "title": "Inspect task routing", "depends_on": []},
    {"key": "verify", "title": "Verify imported task plan", "depends_on": ["inspect"]}
  ]
}
\`\`\`
EOF_EXCHANGE_PLAN
EXCHANGE_PLAN_VALIDATE="$(cd "$PROJECT" && "$AIPA_BIN" exchange validate --root "$PROJECT")"
grep -q '\[VALID:plan\] exchange-plan-routing.md -> exchange-plan-routing-001 (2 tasks)' <<<"$EXCHANGE_PLAN_VALIDATE"
EXCHANGE_PLAN_EXECUTE="$(cd "$PROJECT" && "$AIPA_BIN" exchange execute exchange-plan-routing.md --root "$PROJECT")"
grep -q 'Task plan imported' <<<"$EXCHANGE_PLAN_EXECUTE"
grep -q 'Verify imported task plan' "$SESSION/task-plan.json"
[ -f "$SESSION/from-ai/processed/plan-exchange-plan-routing-001.md" ]

# A plan intentionally left in pending can be imported later with /plan import.
cat > "$SESSION/from-ai/pending/plan-import-later.md" <<EOF_PLAN_LATER
\`\`\`aipa-plan
{
  "protocol": "AIPA/1",
  "kind": "plan",
  "plan_id": "chat-plan-import-later-001",
  "project_id": "$PROJECT_ID",
  "summary": "Verify delayed import",
  "tasks": [
    {"key": "later", "title": "Import a previously validated plan", "depends_on": []}
  ]
}
\`\`\`
EOF_PLAN_LATER
LATER_IMPORT_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/plan import plan-import-later.md' '/quit' | "$AIPA_BIN" chat 2>&1)"
grep -q 'Task plan imported' <<<"$LATER_IMPORT_OUTPUT"
grep -q 'Import a previously validated plan' "$SESSION/task-plan.json"
[ -f "$SESSION/from-ai/processed/plan-chat-plan-import-later-001.md" ]

# M4.6.1: stage a re-plan, explicitly map reusable work, select unfinished work
# for superseding, compare the proposal, then commit in one deliberate action.
cat > "$SESSION/from-ai/pending/replan-review-input.md" <<EOF_REPLAN
\`\`\`aipa-plan
{
  "protocol": "AIPA/1",
  "kind": "plan",
  "plan_id": "chat-plan-replan-001",
  "project_id": "$PROJECT_ID",
  "summary": "Reconcile a replacement implementation plan",
  "tasks": [
    {"key": "implement", "title": "Verify imported task plan", "depends_on": [], "note": "Reuse verified existing work"},
    {"key": "test", "title": "Add re-plan regression coverage", "depends_on": ["implement"]}
  ]
}
\`\`\`
EOF_REPLAN
REPLAN_OUTPUT="$(cd "$PROJECT" && printf '%s\n' \
    '/plan review replan-review-input.md' \
    '/plan reuse chat-plan-replan-001 implement task-00005' \
    '/plan supersede chat-plan-replan-001 task-00006' \
    '/plan diff chat-plan-replan-001' \
    '/plan commit chat-plan-replan-001' \
    '/plan history' \
    '/quit' | "$AIPA_BIN" chat 2>&1)"
grep -q 'Plan proposal staged for review' <<<"$REPLAN_OUTPUT"
grep -q 'Explicit reuse selection saved' <<<"$REPLAN_OUTPUT"
grep -q 'Supersede selection saved' <<<"$REPLAN_OUTPUT"
grep -q 'Reviewed plan committed' <<<"$REPLAN_OUTPUT"
grep -q 'plan_committed' <<<"$REPLAN_OUTPUT"
grep -q '"status":"superseded"' "$SESSION/task-plan.json"
grep -q 'Add re-plan regression coverage' "$SESSION/task-plan.json"
[ ! -e "$SESSION/plan-review-chat-plan-replan-001.json" ]

# A full model response pasted in the conversation REPL is routed and executed without creating an MD file manually.
cat > "$TMP_ROOT/read-response.txt" <<EOF_RESPONSE
Please inspect the project entry point.

\`\`\`aipa-request
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "chat-repl-read-001",
  "project_id": "$PROJECT_ID",
  "files": [
    {"path": "src/main.cpp", "ranges": [{"start_line": 1, "end_line": 5}]}
  ]
}
\`\`\`
EOF_RESPONSE
CHAT_RECEIVE_OUTPUT="$(cd "$PROJECT" && {
    printf '%s\n' '/receive --paste'
    cat "$TMP_ROOT/read-response.txt"
    printf '%s\n' ':end' '/status' '/quit'
} | "$AIPA_BIN" chat)"
grep -q 'Received AIPA READ request' <<<"$CHAT_RECEIVE_OUTPUT"
grep -q 'Read request completed' <<<"$CHAT_RECEIVE_OUTPUT"
[ -f "$SESSION/from-ai/processed/chat-repl-read-001.md" ]
[ -f "$SESSION/to-ai/current/summary.md" ]
[ -f "$SESSION/to-ai/current/response-001.md" ]
grep -q 'Please inspect the project entry point' "$SESSION/conversation.md"

# A malformed AIPA marker is retained in the log and never imported as an executable request.
BAD_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/receive --paste' \
    '```aipa-request' '{ invalid json }' '```' ':end' '/quit' | "$AIPA_BIN" chat 2>&1)"
grep -q 'AIPA protocol marker but is invalid' <<<"$BAD_OUTPUT"

# /approve auto-selects the only valid pending patch and still requires explicit human confirmation.
printf 'int approve_target() { return 2; }\n' > "$PROJECT/src/approve_target.cpp"
APPROVE_SHA="$(sha256sum "$PROJECT/src/approve_target.cpp" | awk '{print $1}')"
cat > "$SESSION/from-ai/pending/approve-patch.md" <<EOF_PATCH
\`\`\`aipa-patch
{
  "protocol": "AIPA/1",
  "kind": "patch",
  "patch_id": "chat-approve-auto-001",
  "project_id": "$PROJECT_ID",
  "summary": "Verify /approve shortcut",
  "operations": [{
    "op": "replace",
    "path": "src/approve_target.cpp",
    "expected_sha256": "$APPROVE_SHA",
    "expected_text": "return 2;",
    "replacement": "return 5;"
  }]
}
\`\`\`
EOF_PATCH
APPROVE_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/approve' 'APPLY chat-approve-auto-001' '/quit' | "$AIPA_BIN" chat)"
grep -q 'Selected pending patch: approve-patch.md' <<<"$APPROVE_OUTPUT"
grep -q 'AIPA patch applied successfully' <<<"$APPROVE_OUTPUT"
grep -q 'return 5;' "$PROJECT/src/approve_target.cpp"
[ -f "$SESSION/from-ai/processed/chat-approve-auto-001.md" ]
[ -f "$PROJECT/.aipa/backups/chat-approve-auto-001/0001.before" ]

# If multiple patches are pending, /approve must not guess which one to apply.
printf 'int approve_left() { return 1; }\n' > "$PROJECT/src/approve_left.cpp"
printf 'int approve_right() { return 2; }\n' > "$PROJECT/src/approve_right.cpp"
LEFT_SHA="$(sha256sum "$PROJECT/src/approve_left.cpp" | awk '{print $1}')"
RIGHT_SHA="$(sha256sum "$PROJECT/src/approve_right.cpp" | awk '{print $1}')"
for side in left right; do
    if [[ "$side" == left ]]; then target='src/approve_left.cpp'; hash="$LEFT_SHA"; patch_id='chat-approve-left-001'; expected='return 1;'; replacement='return 7;';
    else target='src/approve_right.cpp'; hash="$RIGHT_SHA"; patch_id='chat-approve-right-001'; expected='return 2;'; replacement='return 8;'; fi
    cat > "$SESSION/from-ai/pending/approve-$side.md" <<EOF_MULTI
\`\`\`aipa-patch
{
  "protocol": "AIPA/1",
  "kind": "patch",
  "patch_id": "$patch_id",
  "project_id": "$PROJECT_ID",
  "summary": "Verify ambiguous approval is safe",
  "operations": [{
    "op": "replace",
    "path": "$target",
    "expected_sha256": "$hash",
    "expected_text": "$expected",
    "replacement": "$replacement"
  }]
}
\`\`\`
EOF_MULTI
done
AMBIGUOUS_APPROVE_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/next' '/approve' '/quit' | "$AIPA_BIN" chat)"
grep -q 'More than one patch is waiting for approval' <<<"$AMBIGUOUS_APPROVE_OUTPUT"
grep -q 'Next: choose one patch with /approve <filename>' <<<"$AMBIGUOUS_APPROVE_OUTPUT"
grep -q 'return 1;' "$PROJECT/src/approve_left.cpp"
grep -q 'return 2;' "$PROJECT/src/approve_right.cpp"

# Task sessions isolate notes while preserving the original session history.
FOLLOWUP_OUTPUT="$(cd "$PROJECT" && printf '%s\n' '/new follow-up-task' '/notes' \
    '/task goal Investigate a separate follow-up task.' \
    'Only for the follow-up task.' "/use $SESSION_ID" '/notes' '/task' '/quit' | "$AIPA_BIN" chat)"
grep -q 'Switched to session' <<<"$FOLLOWUP_OUTPUT"
grep -q 'No task notes yet' <<<"$FOLLOWUP_OUTPUT"
FOLLOWUP_SESSION="$(find "$WORKSPACE/sessions" -mindepth 1 -maxdepth 1 -type d ! -name "$SESSION_ID" -printf '%f\n' | head -n 1)"
[ -n "$FOLLOWUP_SESSION" ]
grep -q 'Only for the follow-up task' "$WORKSPACE/sessions/$FOLLOWUP_SESSION/session-context.md"
grep -q 'Please add a small command-line calculator' "$SESSION/session-context.md"
grep -q 'Investigate a separate follow-up task' "$WORKSPACE/sessions/$FOLLOWUP_SESSION/task-state.json"
grep -q 'Add a small calculator without changing the current executable contract' "$SESSION/task-state.json"

printf 'AIPA chat CLI integration passed.\n'
