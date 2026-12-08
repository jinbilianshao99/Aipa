# AIPA — AI Project Assistant

**Runtime and CMake version:** 0.3.0

**Platforms:** Linux and Windows via WSL 2

**中文 / English:** The detailed user manual is bilingual: [`docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md`](docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md). / 详细中英文双语使用手册：[`docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md`](docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md)。

AIPA is a local-first C++20 executor for collecting project context, reading indexed files,
and previewing patches for human review. The `executor` commands provide a versioned JSON
subprocess interface for future local model adapters. The terminal chat and file exchange
workflows are also available.

See the [executor and installation guide](docs/EXECUTOR_GUIDE.md) for JSON contracts and
Windows setup, and [release notes](RELEASE.md) for packaging and verification.

## M4.7 — local filesystem operations and AI collaboration

- Direct local commands: `aipa fs ls`, `aipa fs read`, `aipa fs mkdir`, `aipa fs create`, and `aipa fs write`.
- AI can request local file reads through the existing `aipa-request` protocol.
- AI can propose `create_directory`, `create_file`, `write_file`, `replace`, and `insert_after` operations through `aipa-patch`.
- One reviewed patch can create a nested directory tree and files within it.
- Full-file writes require the current SHA-256, preserve backups, and use the transactional writer.
- Transaction journal AIPA-TXN-2 records directory and file entries; AIPA-TXN-1 file-only journals remain recoverable.
- The full operating guide is bilingual (Chinese and English): [`docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md`](docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md).
- All writes still require a local human confirmation. No model API, browser automation, arbitrary shell execution, delete, rename, copy, or project-external write is introduced.

### Quick filesystem examples

```bash
aipa fs ls src
aipa fs read src/main.cpp
aipa fs mkdir src/generated/api/v1
printf 'hello\n' | aipa fs create src/generated/api/v1/hello.txt --yes
printf 'updated\n' | aipa fs write src/generated/api/v1/hello.txt --yes
```

See the bilingual guide for the complete direct and AI-assisted workflow.

## M3 features

- Everything from M0–M2: project initialization, TOML-subset config, recursive scanner, SHA-256 index, Markdown project map/file list, context presets, selectors, byte budgets, and line-aware context splitting.
- AIPA Protocol v1 read requests in a single `aipa-request` Markdown fenced block or raw JSON file.
- Strict JSON parsing: duplicate keys, unknown fields, invalid UTF-8, malformed JSON, invalid nesting, and unsupported shapes are rejected.
- Request validation: project identity, protocol version, safe project-relative paths, request IDs, file/range counts, and sorted non-overlapping one-based inclusive line ranges.
- Multi-file and multi-range reads from indexed UTF-8 text files.
- Descriptor-relative `openat()` / `O_NOFOLLOW` reads, regular-file checks, file-size limits, pre/post-read metadata checks, and SHA-256 validation against the current index and optional AI `expected_sha256`.
- Three layers of read bounds: per-file bytes, total raw bytes read, and total requested lines. Response Markdown is bounded by the local output limit, optional AI budget, and optional lower CLI override.
- Markdown response bundles with source line numbers, file hashes, adaptive code fences, per-file statuses, a summary, and a machine-readable manifest.
- Optional `aipa-instructions.md` companion export in context bundles, containing the current project ID, AIPA Protocol v1 rules, and a read-request template.
- Atomic response bundle publication, mode `0600`, request fingerprinting, duplicate ID protection, and request history inspection.

M3 does **not** connect to AI APIs, automate the browser, execute shell commands, or modify project files. AI can request reads only; all filesystem access remains local and constrained.


## M3.1 features

- A unified `.aipa/chat-exchange/` workspace with versioned workspace/session metadata.
- Multiple task-oriented sessions, active-session switching, session list, status and history.
- `to-ai/current/` as the single recommended upload directory; previous bundles are archived under `to-ai/history/turn-NNNN/`.
- `from-ai/pending/` as the request inbox and `from-ai/processed/` as the verified request archive.
- `aipa exchange prepare` builds an initial context bundle with `00-README.md`, `aipa-instructions.md`, project overview and a local integrity manifest.
- `aipa exchange validate` validates one request or every pending request; `execute` validates and executes a selected request, publishes the read response as the next upload bundle, and archives the request.
- Bundle publication uses a staging directory, SHA-256 metadata, file-size limits and directory rename; a failed staging build leaves the prior current bundle intact.
- Workspace modifications use an inter-process `flock` lock with timeout; metadata files use exclusive temporary files, `fsync()` and `rename()`.
- Reader concurrency is fixed and bounded by `[reader].workers` (1–4, default 2). Output ordering remains request-stable for workers 1/2/4.
- `reader.max_total_read_bytes` defaults to 16 MiB; the total snapshot memory/read plan is bounded using the current project index before worker dispatch.
- Identical request replay checks the persisted request hash before refreshing/reading source files.
- Existing projects with a valid `aipa.toml` but a missing `.aipa/` metadata tree are repaired by the scan path used by `exchange init`; symlinked metadata roots are rejected rather than followed.
- Optional reproducible fixture benchmark via `AIPA_BUILD_BENCHMARKS=ON` and `aipa_benchmark`.

M3.1 keeps the original M3 commands (`aipa request ...` and `aipa context ...`) and AIPA Protocol v1. It still does not call model APIs, automate a browser, execute shell commands, or write/patch project source files.

The M3.1 `fix1` foundation also repairs projects that have a valid `aipa.toml` but no `.aipa/` metadata directory: scanning creates the fixed metadata layout securely. A `.aipa` symlink is rejected, never followed. M4 adds an opt-in-by-command safe writer; reading, validation, and preview remain non-mutating.

## M4.4 features

- `aipa init` defaults to the current project directory and performs configuration setup/open, initial scan, Exchange workspace initialization, default session creation, and first overview bundle generation. Existing project configuration and sessions are preserved on repeated init.
- `aipa chat` opens an interactive terminal conversation; ordinary text becomes a durable task note and slash commands operate AIPA. `aipa` with no arguments resumes chat when run inside an initialized project.
- `conversation.md` records USER/AI/AIPA events per session; `session-context.md` stores persistent user task notes. M4.4.1 rotates old log segments into `conversation-archive/` with SHA-256 sidecars.
- `/send` includes the verified current bundle plus bounded task notes and recent conversation continuity.
- `/receive` accepts clipboard content; `/receive --paste` accepts a multi-line answer terminated by `:end`.
- A single `aipa-request` is validated and executed; a single `aipa-patch` is validated and previewed only. Patch apply still requires separate human approval.
- `aipa chat /new` and `/use` keep independent task sessions and histories.
- No model API, browser automation, GUI, or model-provided shell execution is introduced.
- The M4.4 Linux/GCC 14.2 test matrix passes 8/8 CTest in Release, Debug, ASan, and UBSan. Manjaro/GCC 16.2.1 and a real web-AI round trip remain user-host acceptance items.

## M4.4.1 features

- Added per-session structured task state in `task-state.json`: goal, status, constraints, decisions, completed work, next actions, and verification requirements. Each update increments a revision and validates a canonical SHA-256 checksum.
- Added immutable task checkpoints under `checkpoints/`; `/checkpoint restore` restores task metadata as a new revision and never changes source files, Patch transactions, or Git state.
- Added automatic `conversation.md` rotation before 8 MiB, a 10 MiB active-log hard cap, immutable archive segments with SHA-256 sidecars, and archive count/size caps (100 files / 100 MiB). Old archives are never automatically deleted.
- Added `/task`, `/checkpoint`, `/archives`, and `/integrity` REPL commands.
- `exchange send` includes a bounded Markdown rendering of current structured task state along with the existing verified bundle, task notes, and recent conversation continuity.
- Task state and journal files use session-relative no-follow file access, permission checks, inter-process locks, atomic state writes, and fsync/rename publication.
- Linux/GCC 14.2 test matrix passes 8/8 CTest in Release, Debug, ASan, and UBSan. Sanitizer builds use `-O0 -g`; Release uses the normal Release configuration. Manjaro/GCC 16.2.1 and real web-AI acceptance remain user-host steps.
- Explicit privacy-filtered journal export and full disk-full/crash-window rotation fault injection are not part of this release; see `docs/M4.4.1_DESIGN.md`.

## M4.5 features — low-friction terminal workflow

- `aipa init --chat` initializes/scans the project, prepares the first AI context, and immediately enters the terminal conversation in one command.
- Running `aipa` with no subcommand inside an initialized project resumes its active chat session. Outside an initialized project it prints the one-line first-run instruction.
- `/go [task prompt]` is the everyday send command. An optional prompt is saved as a durable task note and included in the same clipboard handoff; `/go` without text reuses current task context.
- `/back` receives a clipboard answer and automatically records plain analysis, executes a valid read request, or previews a valid patch. `/back --paste` is the terminal-only alternative.
- `/approve` applies the only pending valid patch after displaying the diff and requiring the exact `APPLY <patch_id>` confirmation. If multiple patches are pending, it refuses to guess and lists explicit choices. `/approve <file>` selects one.
- `/next` reports the next recommended action from the pending inbox state without executing anything.
- Existing `/send`, `/receive`, `/apply`, low-level `aipa exchange ...`, and direct protocol-file workflows remain available for compatibility and automation.
- No model API, browser automation, shell execution from AI, or GUI is introduced. Human approval remains mandatory for project writes.

## M4.6 features — AI-proposed task plans and dependency-aware workflow

- Added a strict `aipa-plan` AIPA/1 block so a web AI can propose a structured task breakdown with unique local proposal keys and prerequisite dependencies.
- Added per-session `task-plan.json` with schema version, session identity, revision, canonical SHA-256 checksum, imported plan IDs and task status/dependency metadata.
- AI proposal keys are mapped to AIPA-assigned local task IDs. Dependencies are translated to local IDs and validated as an acyclic graph before import.
- Added `/plan`, `/plan ready`, `/plan add`, `/plan dep`, `/plan start`, `/plan done`, `/plan block`, `/plan todo`, and `/plan import` commands.
- `/back` recognizes one valid `aipa-plan` response and imports it as task metadata. `/back --validate-only` leaves the plan in pending; `/plan import <file>` imports it later.
- `aipa exchange validate/execute` also route task-plan files: validation does not alter task metadata; execution imports the plan and archives the request.
- `/next` recommends a ready task when no higher-priority pending action exists. It never starts or executes a task automatically.
- `/send` includes a bounded Markdown rendering of the current plan; `/integrity` verifies the persisted task-plan file.
- Task start/completion is blocked until prerequisites are done. Blocking and returning an in-progress task to todo require a reason. Completed tasks are immutable.
- Task plans are workflow metadata only. They never authorize shell execution, source writes, or bypass Patch approval.
- M4.6.1 adds `/plan review`, `/plan diff`, `/plan reuse`, `/plan supersede`, `/plan commit`, and `/plan history`. Reuse/supersede choices are explicit; completed tasks remain immutable; old v1 task-plan files are read and upgraded to schema v2 on mutation.
- Development verification: Release, Debug, ASan and UBSan each passed 8/8 CTest (32/32 total) on Linux x86_64 / GCC 14.2.0. Clean-archive acceptance is recorded in `RELEASE.md` and `docs/M4.6.1_IMPLEMENTATION.md`.

See [`docs/M4.6.1_DESIGN.md`](docs/M4.6.1_DESIGN.md), [`docs/M4.6.1_IMPLEMENTATION.md`](docs/M4.6.1_IMPLEMENTATION.md), [`docs/USER_GUIDE.md`](docs/USER_GUIDE.md), and [`docs/PROJECT_STATUS_AND_ROADMAP.md`](docs/PROJECT_STATUS_AND_ROADMAP.md) for the architecture, workflow, test report, limitations and roadmap.

## Requirements

- Linux (initial target: Manjaro x86_64).
- CMake 3.20 or newer.
- C++20 compiler (GCC 11+ or Clang 13+ recommended).
- Ninja or GNU Make.
- No third-party runtime or development dependencies. SHA-256 and the request JSON parser are built in. The TOML parser supports the AIPA configuration subset, not the full TOML 1.0 specification.

On Manjaro:

```bash
sudo pacman -S --needed base-devel cmake ninja git unzip xclip
```

When a download command reports `cannot find or open`, first locate the browser-downloaded archive instead of continuing in an old source directory:

```bash
find "$HOME/Downloads" "$HOME/work/Aipa" -type f \
  -name 'AIPA-v0.2.6-M4.6.1.zip' -print 2>/dev/null
```

Unzip using the exact path returned by `find`.

## Build

```bash
cmake --preset release
cmake --build --preset release --parallel "$(nproc)"
ctest --preset release
```

Debug:

```bash
cmake --preset debug
cmake --build --preset debug --parallel "$(nproc)"
ctest --preset debug
```

## Install

```bash
sudo cmake --install build-release
```

The executable is normally installed to `/usr/local/bin/aipa`.

For interactive zsh sessions, comments in pasted command blocks may be interpreted as shell input unless interactive comments are enabled. Run `setopt interactivecomments` (and optionally add it to `~/.zshrc`) or paste only the executable command lines.

## Quick start

For the full first-project and daily conversation flow, see [`docs/USER_GUIDE.md`](docs/USER_GUIDE.md).

For a new project, enter its directory and initialize everything while opening the chat in one command:

```bash
mkdir -p ~/work/MyProject
cd ~/work/MyProject
aipa init --name "My Project" --chat
```

For an existing initialized project, simply run `aipa` (or the explicit `aipa chat`) to resume the active session.

The shortest daily loop is:

```text
/go Analyze the current project and identify the next implementation step.
# Switch to Gemini/ChatGPT and paste with Ctrl+V.
# Copy the complete AI reply.
/back
# Read requests run automatically; patches are previewed but never applied automatically.
/approve
# Only if there is exactly one pending patch: review the displayed diff and type APPLY <patch_id>.
/go Continue based on the last result.
```

`/go <task>` saves the prompt as a durable task note and sends it with the current verified project bundle, structured task state, and bounded recent conversation. `/back` accepts clipboard content; `/back --paste` accepts a multi-line terminal paste finished by a line containing `:end`. Plain AI analysis is recorded without a project action. A read request is validated and executed automatically. A patch is validated and previewed only. `/approve` selects a patch only when exactly one valid pending patch exists; if there are multiple, choose one explicitly with `/approve <filename>`. It always requires the full human confirmation token before writing.

For a project already configured by an earlier AIPA version, `aipa init --chat` refreshes the index and preserves settings and sessions before entering the active chat. Use `/prepare` only when you explicitly want to regenerate the initial overview bundle.

## Low-level protocol workflow (manual/advanced)

The conversational workflow above is recommended for daily use. The following direct-file commands remain available for debugging, scripts, and users who intentionally want to manage protocol request files themselves. Save the AI response containing exactly one `aipa-request` fenced code block as `request-0001.md`. Example:

````markdown
Please inspect the network connection implementation.

```aipa-request
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "read-20261202-0001",
  "project_id": "<project-id-from-aipa-context>",
  "budget": {"max_output_bytes": 30000},
  "files": [
    {
      "path": "src/network.cpp",
      "ranges": [
        {"start_line": 1, "end_line": 120},
        {"start_line": 240, "end_line": 280}
      ]
    }
  ]
}
```
````

Validate it:

```bash
aipa request validate request-0001.md
```

Execute it:

```bash
aipa request execute request-0001.md
```

Tighten local output limits for that execution:

```bash
aipa request execute request-0001.md --max-bytes 20000 --chunk-bytes 12000
```

Inspect stored results:

```bash
aipa request history
aipa request show read-20261202-0001
```

## First-time project workflow (M4.4)

AIPA is designed as a terminal-side worker for web-based AI chat. The model (Gemini, ChatGPT, Claude, or another model) remains in the browser; the human relays messages between the browser and AIPA. AIPA scans the local project, packages context, receives structured requests, reads files, previews patches, applies only explicitly approved patches, and keeps a durable per-session record. It does not call model APIs, control a browser, or execute AI-provided shell commands.

### Initialize a new project in its own directory

The simplest workflow is to enter the project directory and run `aipa init` with no path argument:

```bash
mkdir -p ~/work/MyNewProject
cd ~/work/MyNewProject
aipa init --name "My New Project"
```

`aipa init` performs the initial setup in one operation:

1. Creates `aipa.toml` if it does not exist. If a valid `aipa.toml` already exists, its project name and settings are preserved.
2. Creates or safely repairs the required `.aipa/` metadata directories; unsafe symlink substitutions are rejected.
3. Scans the project and creates/refreshes the project index.
4. Initializes `.aipa/chat-exchange/` and creates a default session if no active session exists.
5. Generates the first overview bundle and AIPA instructions in `to-ai/current/`.

Then enter the interactive terminal workflow:

```bash
aipa chat
```

For an existing AIPA project, `aipa init` is safe to run again: it refreshes the project index and preserves the active session and existing current upload bundle. Use `/prepare` inside `aipa chat` to publish a refreshed overview. To initialize scanning/configuration without an Exchange workspace, use `aipa init --no-exchange`.

### The conversational work loop

Inside `aipa chat`, ordinary text is saved as a task note. Slash commands operate AIPA. No request Markdown file needs to be created manually.

```text
$ aipa chat
AIPA Terminal Conversation
Project:  My New Project
Session:  20261202-001 (project-work)
aipa[project-work]> I want to understand the architecture and identify the safest place to add a settings panel.
Saved task note. It will be included in the next /send.
aipa[project-work]> /send
AIPA upload bundle copied to system clipboard.
Next: paste it into Gemini or ChatGPT with Ctrl+V.
```

The human then switches to Gemini/ChatGPT, pastes the clipboard content, and asks the model to analyze the project and return one AIPA/1 request block when it needs local work. After copying the model's complete answer, the human returns to the terminal:

```text
aipa[project-work]> /receive
```

`/receive` reads the complete response from the system clipboard. If clipboard support is unavailable, use terminal paste mode:

```text
aipa[project-work]> /receive --paste
Paste the complete AI answer. Finish with a line containing only :end.
```

Paste the entire answer, then enter `:end` on its own line. This avoids temporary files and shell heredoc quoting problems.

AIPA automatically classifies and routes exactly one AIPA protocol request:

- **`aipa-request`:** strict validation followed by read-only local execution. The result becomes the next `to-ai/current/` bundle.
- **`aipa-patch`:** strict validation and Diff preview only. Source files remain unchanged until the human explicitly applies the proposal.
- **Plain AI analysis:** saved to the conversation log; no filesystem operation is triggered.
- **Malformed, mixed, or unknown protocol blocks:** rejected; no runnable request is imported.

If a patch preview is produced, inspect it and then run the `/apply <received-file>` command shown or suggested by AIPA. AIPA asks for the exact `APPLY <patch_id>` confirmation. The non-interactive `--yes` option is reserved for automation after a human has already inspected the Diff; it is not used by the conversational workflow.

After a read or successful patch application, run `/send` again. The updated bundle, result manifest, relevant task notes, and bounded recent conversation context are copied together. Paste that into the web AI for the next reasoning round. Repeat until the task is complete.

### Interactive commands

| Command | Action |
|---|---|
| `/send` | Copy the verified current bundle plus task continuity to clipboard |
| `/send --stdout` | Print the same upload payload |
| `/receive` | Receive the full AI answer from clipboard |
| `/receive --paste` | Paste a multi-line AI answer until `:end` |
| `/receive --validate-only` | Import/validate from clipboard without read execution or patch preview |
| `/apply <file>` | Apply a previously previewed patch after exact confirmation |
| `/scan` | Refresh the project index |
| `/prepare` | Generate a fresh overview bundle |
| `/status` | Show active session and Exchange status |
| `/history` | List Exchange turns |
| `/log` | Show recent conversation record |
| `/notes` | Show persistent task notes |
| `/task` | Show structured task goal, status, constraints, decisions, completed work, next actions, and verification requirements |
| `/task goal <text>` | Set the task goal |
| `/task status active\|blocked\|paused\|completed` | Update task status |
| `/task constraint\|decision\|done\|next\|verify <text>` | Add a structured task item |
| `/checkpoint [save]` | Create an immutable task-state checkpoint |
| `/checkpoint list\|show <id>\|restore <id>` | Inspect or restore task metadata; restore requires explicit confirmation |
| `/archives` | List immutable conversation journal archives |
| `/integrity` | Verify task-state, checkpoint, and archived journal checksums |
| `/note <text>` | Save a task note explicitly |
| `/new <name>` | Create and switch to another task session |
| `/use <session-id>` | Switch to an existing session |
| `/help` | Show interactive help |
| `/quit` | Exit; all records remain on disk |

### Session records and continuity

Each task session has its own history:

```text
.aipa/chat-exchange/
├── workspace.json
├── active-session.json
└── sessions/<session-id>/
    ├── session.json
    ├── conversation.md       # append-only human, AI and AIPA event journal
    ├── session-context.md    # persistent user task notes
    ├── to-ai/
    │   ├── current/           # only the current recommended upload bundle
    │   └── history/           # previous immutable turn bundles
    └── from-ai/
        ├── pending/           # normalized AIPA requests received from the model
        └── processed/         # successfully processed request originals
```

`conversation.md` rotates before 8 MiB and has a 10 MiB active-segment hard cap; `conversation-archive/` retains immutable older segments with SHA-256 sidecars up to 100 files / 100 MiB. No archive is automatically deleted. `session-context.md` has a 256 KiB hard cap. The send payload includes a bounded recent tail of notes and conversation, plus a Markdown rendering of current structured task state; omitted older material remains in the local records. The bundle itself is still manifest-verified (byte count and SHA-256) and subject to `[exchange].max_bundle_bytes` plus its upload continuity allowance. Do not treat local conversation logs as secret storage: avoid entering passwords, API keys, private keys, or unrelated sensitive information as task notes.

Use `/new feature-name` when beginning a separate task. Use `/use <session-id>` to resume an existing task. The current session and all history remain local to the project. Run `aipa chat --root <project-path>` to open another project's terminal session without changing the shell's current directory.

### Low-level commands remain available

The conversational commands are a convenience layer over the M3/M4 services; lower-level commands remain supported for scripts and debugging:

```bash
aipa exchange send --stdout
aipa exchange receive --clipboard
aipa exchange receive --validate-only
aipa exchange status
aipa exchange history
aipa exchange patch validate patch.md
aipa exchange patch preview patch.md
aipa exchange patch apply patch.md
```

On Manjaro XFCE/X11, install `xclip` for clipboard integration:

```bash
sudo pacman -S --needed xclip
```

Alternatively, `xsel` is supported. Clipboard integration is optional; `/receive --paste` and `/send --stdout` work as terminal alternatives.

````markdown
```aipa-patch
{
  "protocol": "AIPA/1",
  "kind": "patch",
  "patch_id": "patch-20261202-0001",
  "project_id": "<project-id-from-aipa-context>",
  "summary": "Correct the return value",
  "operations": [
    {
      "op": "replace",
      "path": "src/example.cpp",
      "expected_sha256": "<exact-current-file-sha256>",
      "expected_text": "return 0;",
      "replacement": "return 1;"
    }
  ]
}
```
````

Save the block into the active exchange session's `from-ai/pending/` directory. Then validate and review the preview before applying:

```bash
aipa exchange patch validate patch-0001.md
aipa exchange patch preview patch-0001.md
# Inspect the displayed diff and the saved .aipa/patches/<patch-id>/preview.diff
# Only after deciding to proceed:
aipa exchange patch apply patch-0001.md
```

Interactive apply asks you to type the exact confirmation `APPLY <patch_id>`. In a non-interactive terminal, pass `--yes` only after reviewing the preview:

```bash
aipa exchange patch apply patch-0001.md --yes
```

A successful exchange apply archives the input request under `from-ai/processed/` and publishes `apply-result.md`, `preview.diff`, and `patch-manifest.json` in the next `to-ai/current/` bundle. Upload those result files to the AI so it can verify the operation before continuing. A proposal is not an applied change until the result reports `Status: SUCCESS`.

Direct project-root commands are also available:

```bash
aipa patch validate patch.md
aipa patch preview patch.md
aipa patch apply patch.md       # interactive confirmation
```

Additional inspection and recovery commands:

```bash
aipa patch history
aipa patch show <patch-id>
aipa patch recover
```

### Writer configuration

M4 adds optional `[writer]` settings. Older project configurations remain valid and receive these defaults:

```toml
[writer]
require_confirmation = true
create_backup = true
allow_create = true
allow_delete = false
allow_rename = false
allow_outside_project = false

[writer.limits]
max_single_file_bytes = 5242880
max_transaction_files = 20
max_total_transaction_bytes = 16777216
```

Delete, rename, and project-external writes are not implemented. Setting `allow_outside_project = true` is rejected by the writer rather than enabling external writes. Parent directories for `create_file` must already exist.

## Structured task state and journal reliability (M4.4.1)

Inside `aipa chat`, use structured task commands to keep long-running work coherent:

```text
/task
/task goal Implement a settings manager without changing the public CLI.
/task constraint Keep C++20 and do not add a network dependency.
/task decision Reuse the existing configuration loader.
/task done Inspect the current parser and tests.
/task next Design the settings schema migration.
/task verify Release, Debug, ASan and UBSan tests.
/task status active
```

Save a task checkpoint before a major design change or handoff:

```text
/checkpoint
/checkpoint list
/checkpoint show checkpoint-000001
/checkpoint restore checkpoint-000001
```

Restore asks for `RESTORE <checkpoint-id>`. It restores task metadata only; it does not roll back source code, Patch transactions, or Git. Checkpoints are immutable and each has a SHA-256 checksum.

Inspect conversation history rotation and integrity:

```text
/archives
/integrity
/log
```

The current journal rotates before 8 MiB and has a 10 MiB hard cap. Archives are never automatically deleted; archive storage has a 100-file / 100-MiB cap. If that cap is reached, AIPA fails visibly instead of deleting history. The active journal SHA-256 printed by `/integrity` is a current fingerprint; archived segments have stable SHA-256 sidecars. A SHA-256 sidecar detects content changes but is not a digital signature.

`/send` includes a bounded Markdown view of the current structured task state. It does not upload internal task-state JSON, lock files, or every checkpoint automatically.

## AI task plans and dependency workflow (M4.6 / M4.6.1)

Ask the web AI to decompose a larger request into an `aipa-plan` block. `/back` imports a valid plan into the current session. Inspect it with:

```text
/plan
/plan ready
/plan start task-00001
/plan done task-00001
/next
```

The plan is metadata only. It does not execute commands. Dependencies must be completed before a task can start or be marked done. For a re-plan, receive the proposal with `/back --validate-only`, then use `/plan review`, `/plan diff`, explicit `/plan reuse` and `/plan supersede` selections, and `/plan commit`. Completed tasks stay immutable; superseded tasks remain in the plan history. See [`docs/M4.6.1_DESIGN.md`](docs/M4.6.1_DESIGN.md) and [`docs/USER_GUIDE.md`](docs/USER_GUIDE.md).

A plan received with `/back --validate-only` remains in pending. Import it later with:

```text
/plan import received-<timestamp>-plan-<plan-id>.md
```

The exact filename is printed when the request is received. The low-level equivalent is `aipa exchange validate` followed by `aipa exchange execute <pending-plan-file.md>`.

## Reader configuration

Existing M0–M2 configurations remain valid. Missing M3 reader settings receive safe defaults. The generated `[reader]` section is:

```toml
[reader]
max_ranges = 50
max_files = 100
max_output_bytes = 50000
max_chunk_bytes = 40000
max_file_bytes = 1048576
max_request_bytes = 262144
max_total_lines = 20000
max_total_read_bytes = 16777216
workers = 2

[exchange]
enabled = true
root = ".aipa/chat-exchange"
keep_history = true
max_sessions = 100
max_bundle_bytes = 200000
max_incoming_bytes = 1048576
```

`[exchange]` is new in M3.1; `max_incoming_bytes` was added for the M4.3 terminal receive workflow. Old M0–M3 configurations remain valid and receive the defaults above. `reader.workers` must be between 1 and 4. AI-supplied output budgets and CLI overrides can only lower the configured local maximum; they cannot raise it. Limits count bytes, not model tokens. Requests that exceed the complete response budget are rejected rather than silently truncated.

## Security model

- No AI model receives direct filesystem or shell access.
- Requests are strict JSON; unknown fields are rejected.
- Only files in the fresh M1 index are eligible.
- Absolute paths, path traversal, control characters, `.aipa` metadata access, and symlinks are rejected.
- Files are read through directory descriptors with `openat()` and `O_NOFOLLOW`.
- The file snapshot is hashed and checked against the fresh index and AI-provided expected hash.
- Response files are created exclusively with owner-only permissions and atomically published as a directory.
- M3 read operations never modify project source files. M4 source writes are available only through a separately validated patch and explicit local confirmation.

See [`docs/M4.4_DESIGN.md`](docs/M4.4_DESIGN.md), [`docs/M4.4_IMPLEMENTATION.md`](docs/M4.4_IMPLEMENTATION.md), [`docs/M4_DESIGN.md`](docs/M4_DESIGN.md), [`docs/M4_IMPLEMENTATION.md`](docs/M4_IMPLEMENTATION.md), [`docs/M3.1_DESIGN.md`](docs/M3.1_DESIGN.md), [`docs/M3.1_IMPLEMENTATION.md`](docs/M3.1_IMPLEMENTATION.md), [`docs/M3_DESIGN.md`](docs/M3_DESIGN.md), [`docs/M2_DESIGN.md`](docs/M2_DESIGN.md), [`docs/M1_DESIGN.md`](docs/M1_DESIGN.md), and [`docs/M0_DESIGN.md`](docs/M0_DESIGN.md).

## Roadmap

- **M0:** engineering foundation and project configuration.
- **M1:** project scanner and file index.
- **M2:** bounded Markdown context generation.
- **M3:** AI read request protocol and execution.
- **M3.1:** unified exchange workspace, session/turn archive, bounded concurrent reads and benchmark tooling.
- **M4:** structured patch proposals, transactional file writes, backups, rollback, and recovery.
- **M4.3:** terminal-first exchange send/receive, clipboard integration, bounded response ingestion, and read/patch auto-dispatch.
- **M4.4:** project bootstrap (`aipa init`), interactive terminal conversation (`aipa chat`), persistent per-session journal/task notes, and automatic context continuity.
- **M4.5:** low-friction CLI workflow: `aipa init --chat`, bare `aipa` to resume, `/go [prompt]`, `/back`, single-patch `/approve`, and `/next`.
- **M4.6:** AI-proposed task plans, dependency DAG, ready-task guidance, task-plan persistence and inbox routing.
- **M4.6.1:** reviewed plan diff/re-plan, explicit task reuse and superseding unfinished tasks without deleting history; schema-v2 revision events and schema-v1 migration.
- **M4.7:** project-scoped filesystem commands and directory-aware patch transactions.
- **0.3.0:** model-independent JSON executor interface and Linux/WSL 2 release packaging.
- **M4.8 (planned):** task-linked build/test evidence and structured failure feedback.
- **M5 (planned):** Qt 6 desktop front end built on the same application services; no GUI is required for the CLI milestones.
- **Later:** code-symbol analysis, semantic navigation, test/build orchestration, and optional local integration adapters.
