# AIPA User Guide — CLI-first AI-assisted development

**Current release / 当前版本:** `0.2.7-M4.7`  
**Bilingual complete local-operations manual / 完整中英文双语本地操作手册:** [LOCAL_OPERATIONS_GUIDE_ZH_EN.md](LOCAL_OPERATIONS_GUIDE_ZH_EN.md)

This guide describes the intended workflow for AIPA v0.2.7-M4.7 on Linux. It assumes the AI model runs in a separate web chat (Gemini, ChatGPT, Claude, etc.) and the human relays messages between the browser and terminal.

## 1. The operating model

- **Human:** chooses goals, relays content, reviews diffs, grants write approval, and decides whether work is complete.
- **Web AI:** analyzes supplied project context, proposes task plans, asks AIPA to read source, and proposes constrained patches.
- **AIPA:** scans the local project, builds context, validates protocol blocks, reads indexed source, stores task state, previews patches, and applies only explicitly approved changes.

AIPA does not connect to model APIs, control the browser, or execute model-provided shell commands.

## 1.1 M4.7 local filesystem operations (bilingual manual)

The direct local commands are `aipa fs ls`, `aipa fs read`, `aipa fs mkdir`, `aipa fs create`, and `aipa fs write`. AI can use `aipa-request` to read source, and `aipa-patch` operations `create_directory`, `create_file`, and `write_file` to propose local changes. All writes still require diff review and human confirmation. See [the full Chinese/English guide](LOCAL_OPERATIONS_GUIDE_ZH_EN.md) for examples and safety details.

本地命令包括 `aipa fs ls/read/mkdir/create/write`。AI 通过 `aipa-request` 请求读取文件，通过 `aipa-patch` 的 `create_directory/create_file/write_file` 提议本地修改；写入仍须人工审核 Diff 并确认。完整操作示例和安全边界请阅读[中英文双语手册](LOCAL_OPERATIONS_GUIDE_ZH_EN.md)。

## 2. Install and start

Install the build dependencies appropriate for your Linux distribution (CMake, Ninja, GCC/Clang and pthread support). On Manjaro/XFCE/X11, `xclip` is the recommended clipboard helper:

```bash
sudo pacman -S --needed cmake ninja gcc xclip
```

Build from source:

```bash
cmake --preset release
cmake --build --preset release --parallel "$(nproc)"
ctest --preset release --output-on-failure
sudo cmake --install build-release
rehash
```

Check the installed version:

```bash
aipa --version
```

## 3. Create a new project

In the directory where the project should live:

```bash
mkdir -p ~/work/MyProject
cd ~/work/MyProject
aipa init --name "My Project" --chat
```

The initialization workflow creates or opens `aipa.toml`, scans the project, creates `.aipa/`, initializes the Exchange workspace, creates the default session, prepares the first overview bundle, and enters `aipa chat`.

For a project that should be initialized without entering the REPL:

```bash
aipa init --name "My Project"
aipa chat
```

Repeated initialization is intended to preserve an existing project identity and session history. Do not delete `.aipa/` to “reset” a project unless you deliberately intend to discard AIPA metadata and have a backup.

## 4. Resume an existing project

From an initialized project or one of its subdirectories:

```bash
cd ~/work/MyProject
aipa
```

AIPA resumes the active session. If no initialized project is found, it prints the initialization instruction rather than creating project metadata unexpectedly.

## 5. The everyday loop

The common workflow is:

```text
/go <goal or next task>
  -> paste the clipboard content into the web AI
  -> copy the AI's complete answer
/back
  -> inspect AIPA's result
  -> /approve when a patch is pending
  -> /next or /go for the next round
```

### 5.1 Send context

```text
/go Implement a configuration hot-reload feature. First inspect the current architecture and identify the files that own configuration loading.
```

AIPA saves the prompt as a task note, assembles the current bundle plus bounded task notes, task state, structured task plan and recent conversation context, and copies it to the clipboard. Switch to Gemini/ChatGPT and paste with Ctrl+V.

If the prompt is already recorded in task state and you only want to send the current context:

```text
/go
```

### 5.2 Receive an AI answer

Copy the entire response from the web chat, then run:

```text
/back
```

AIPA classifies the response:

- ordinary prose is saved to `conversation.md`;
- one `aipa-plan` is validated and imported as task metadata;
- one `aipa-request` is validated and executed as a local source read;
- one `aipa-patch` is validated and previewed, but not applied;
- invalid or mixed protocol blocks are rejected and recorded.

Without a clipboard helper, use `/back --paste`, paste the complete answer, then enter `:end` alone on a line.

### 5.3 Approve a patch

If exactly one valid patch is pending:

```text
/approve
```

AIPA shows the diff and asks for the exact confirmation phrase:

```text
APPLY <patch_id>
```

Review the entire diff before entering the phrase. If multiple patches are pending, AIPA refuses to guess; specify the intended pending filename using `/approve <file>`.

A patch is not considered applied until AIPA reports success. The AI's statement that a patch was applied is not evidence.

### 5.4 Continue

```text
/next
```

`/next` suggests a safe next action, such as reviewing a pending patch, looking at a ready task, sending a question, or updating the plan. It does not execute commands.

## 6. Task state and plan management

M4.4.1 task state and M4.6 task plan serve different purposes:

- `/task` records the overall goal, status, constraints, decisions, completed work, next actions and verification expectations.
- `/plan` records small tasks and prerequisites as a dependency graph.

### 6.1 Task state examples

```text
/task goal Add configuration hot reload
/task constraint Preserve the existing public API
/task decision Reuse the current configuration parser
/task next Inspect the configuration owner and reload lifecycle
/task verify Release, Debug, ASan and UBSan tests
/task status active
```

### 6.2 Ask the AI for a plan

Send the goal with `/go`. The AI instructions explain the `aipa-plan` schema. A typical response includes one block:

````markdown
```aipa-plan
{
  "protocol": "AIPA/1",
  "kind": "plan",
  "plan_id": "config-reload-001",
  "project_id": "<project-id-from-context>",
  "summary": "Implement configuration reload in small verifiable steps",
  "tasks": [
    {"key": "inspect", "title": "Inspect current config loading", "depends_on": []},
    {"key": "design", "title": "Design reload lifecycle", "depends_on": ["inspect"]},
    {"key": "implement", "title": "Implement reload support", "depends_on": ["design"]},
    {"key": "test", "title": "Add and run reload tests", "depends_on": ["implement"]}
  ]
}
```
````

Copy the complete response and `/back`. The normal `/back` route preserves the M4.6 append-only import behavior: it validates the plan and appends its tasks as new local task IDs. It does not execute anything from this plan. When the AI is revising existing work, use the reviewed re-plan workflow below instead of the append-only route.

### 6.3 Inspect and update tasks

```text
/plan
/plan ready
/plan start task-00001
/plan done task-00001
/plan block task-00002 Waiting for an API design decision
/plan todo task-00003 Implementation needs to be split into smaller work
```

A task with prerequisites can be started or completed only when every prerequisite is `done`. A blocked task requires a reason. A completed task cannot be reopened; create a follow-up task instead.

Add tasks manually:

```text
/plan add Add regression tests for malformed configuration
```

Add a dependency manually:

```text
/plan dep task-00005 task-00004
```

### 6.4 Validate now, import later

If you use:

```text
/back --validate-only
```

AIPA validates the proposal and leaves it in `from-ai/pending/` without changing the task plan. To import it later:

```text
/plan import received-<timestamp>-plan-<plan-id>.md
```

The exact filename is printed when the response is received. Low-level users can also use:

```bash
aipa exchange validate

aipa exchange execute <pending-plan-file.md>
```


### 6.5 Review and safely re-plan an existing task graph (M4.6.1)

Use this workflow when an AI proposes a revised plan and you want to retain some existing tasks or retire obsolete unfinished tasks. It is intentionally separate from the append-only `/plan import` path.

First receive the AI answer without importing the task plan:

```text
/back --validate-only
```

AIPA prints the pending filename. Stage it for comparison:

```text
/plan review received-<timestamp>-plan-<plan-id>.md
/plan diff <plan-id>
```

The comparison reports exact-title matches as suggestions only. **AIPA never automatically reuses a task.** To explicitly map a proposal key to a local task ID:

```text
/plan reuse <plan-id> <proposal-key> <existing-task-id>
```

To select an unfinished local task for retirement by this proposal:

```text
/plan supersede <plan-id> <existing-task-id>
```

Review again, then commit only when every selection is correct:

```text
/plan diff <plan-id>
/plan commit <plan-id>
/plan history
```

Commit behavior:

- A reused task keeps its original local ID, title, status and dependency edges. New proposal tasks can depend on that reused local ID.
- Unmapped proposal tasks receive new local IDs. They are never merged merely because titles look similar.
- Only explicitly selected unfinished tasks become `superseded`; they are not deleted.
- A completed task cannot be reused or superseded by the re-plan operation; it remains immutable history.
- AIPA refuses to supersede a prerequisite if an active dependent would be left pointing at it. Select the dependent for superseding too, or revise the selection.
- A failed commit leaves the task graph unchanged and keeps the review available for correction.
- After a successful commit, the review is closed and the same `plan_id` cannot be committed again.

The task-plan store records revision events for staging, task additions, dependency changes, status changes, legacy imports and reviewed commits. `/plan history` shows the latest 50 by default. The commit event records the explicit reuse and supersede selections.

`/plan import <file>` and ordinary `/back` retain the M4.6 additive behavior. They do not perform task reuse or superseding. Use `/back --validate-only` followed by `/plan review` for a re-plan that needs reconciliation.

## 7. Checkpoints and history

Task checkpoints restore task metadata only; they do not restore source files, Git state, Patch transactions, or backups.

```text
/checkpoint
/checkpoint list
/checkpoint show checkpoint-000001
/checkpoint restore checkpoint-000001
```

Restore requires the exact confirmation string shown by AIPA.

Conversation log commands:

```text
/log
/archives
/integrity
/history
```

The full journal and archives remain local. `/send` includes bounded recent context, not an unlimited copy of the entire history.

## 8. Multiple tasks and sessions

Create a separate session for a genuinely separate objective:

```text
/new refactor-config-parser
```

Switch back:

```text
/use <session-id>
```

Each session has its own conversation, task state, checkpoints, plan DAG, pending inbox, processed inbox and handoff history. Use one session per independent body of work to avoid mixing requirements and AI context.

## 9. Project and session files

```text
<project>/
├── aipa.toml
└── .aipa/
    ├── index/
    ├── exports/
    ├── responses/
    ├── patches/
    ├── backups/
    ├── transactions/
    └── chat-exchange/
        ├── workspace.json
        ├── active-session.json
        └── sessions/<session-id>/
            ├── session.json
            ├── conversation.md
            ├── conversation-archive/
            ├── session-context.md
            ├── task-state.json
            ├── task-plan.json
            ├── checkpoints/
            ├── to-ai/current/
            ├── to-ai/history/
            └── from-ai/
                ├── pending/
                └── processed/
```

Treat `.aipa/` as operational data. Back it up before manual edits or cleanup. Do not put API keys, passwords, browser cookies or private keys in handoff notes or AI requests.

## 10. Privacy and safety recommendations

- Inspect `to-ai/current/` before uploading it. Project files can contain internal paths, private endpoints, user names, or accidental secrets.
- Keep credentials out of code samples and task notes.
- Do not run arbitrary shell commands returned by the AI.
- Review every patch diff and understand the target files before approving.
- Keep a Git commit or backup before testing a patch on a valuable project.
- Do not delete pending requests, backups or transaction records to silence an error.
- Remember that task-plan status is local workflow metadata; it is not a substitute for actual test evidence.

## 11. Troubleshooting

### `PROJECT_NOT_FOUND`

Run `pwd` and confirm you are in the project root or a subdirectory of a directory containing `aipa.toml`. Initialize a new project with `aipa init --chat` only when that is the intended project root.

### Clipboard command unavailable

On Manjaro/X11:

```bash
sudo pacman -S --needed xclip
```

Then start a new shell or run `rehash` if needed. Use `/back --paste` as a terminal fallback.

### Wrong project ID in an AI response

Regenerate the response from the latest `to-ai/current` bundle. Do not manually replace the ID unless you have confirmed that the proposal was intended for the current project.

### Plan import rejected as duplicate

A `plan_id` may only be imported once per session. Inspect `/plan` and the processed/pending directories. If the AI is proposing new work, ask it to create a new plan ID and avoid repeating existing tasks.

### Task cannot start

Run `/plan` or `/plan ready`; complete its prerequisite tasks first, or change the plan through a reviewed dependency edit. AIPA intentionally does not ignore prerequisites.

### Integrity check reports a problem

Run `/integrity`, retain the relevant task-plan/journal/checkpoint files and error output, and investigate before deleting or rewriting metadata.

## 12. Limits in M4.6.1

- No model API, browser automation, or GUI.
- No automatic command execution or test runner.
- No cross-session task dependencies.
- No automatic AI task completion.
- Re-plan decisions are explicit but task identity is user-selected; AIPA does not infer semantic equivalence or automatically update a reused task's title/dependencies.
- Reviewed proposal files are retained in the pending inbox after commit for traceability; committed plan IDs prevent replay.
- Manjaro GCC 16.2.1 host validation and a real web-AI end-to-end pass are separate acceptance steps.
