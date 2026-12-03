# AIPA Project Status and Roadmap

**Current release:** `0.2.7-M4.7`  
**Product shape:** local-first C++20 CLI; web AI via human relay; no GUI or model API in the current milestone line.

This document separates implemented capabilities, automated test evidence, user-host acceptance, and future work. A source feature is not considered fully accepted on the user's machine until it has also been built and exercised on the user's Manjaro environment.

## 1. Product definition

AIPA is a local project assistant that gives a web AI a controlled, auditable way to inspect and propose changes to a local software project. The human remains responsible for product goals, message relay, diff review, approval and final verification.

### Roles

| Actor | Responsibility |
|---|---|
| Human | Chooses goals, reviews data shared with AI, relays messages, approves writes, validates outcomes. |
| Web AI | Analyzes supplied context, proposes plans, requests source reads, proposes constrained patches. |
| AIPA | Scans/indexes the project, produces context, validates protocols, reads files, persists work state, previews patches, applies explicitly approved changes and records results. |

## 2. Milestone status

| Milestone | Capability | Current status |
|---|---|---|
| M0 | CMake project foundation, project configuration, CLI baseline | Implemented; original host build was verified by the user. |
| M1 | Recursive scan, file classification, hash/index, project map | Implemented in the current baseline. |
| M2 | Context presets, file selection, byte budgets and Markdown bundles | Implemented in the current baseline. |
| M3 | AIPA/1 source-read requests, safe reader, response bundles and idempotency | Implemented in the current baseline. |
| M3.1 | Exchange workspace, sessions, current/history handoff and bounded read workers | Implemented in the current baseline. |
| M4 | AIPA patch proposal, preview, human-confirmed write, backup and transaction recovery | Implemented in the current baseline; deeper fault-injection and host tests remain acceptance items. |
| M4.3 | Clipboard send/receive, protocol recognition and automatic handoff | Implemented in the current baseline. |
| M4.4 | One-command project onboarding and interactive terminal conversation | Implemented in the current baseline. |
| M4.4.1 | Structured task state, immutable task checkpoints and journal archive/integrity | Implemented in the current baseline. |
| M4.5 | `/go`, `/back`, `/approve`, bare `aipa` resume, low-step CLI workflow | Implemented in the current baseline. |
| **M4.6** | AI-proposed task DAG, dependency-aware ready queue and task-plan context | **Implemented in this release; host acceptance pending.** |
| **M4.6.1** | Reviewed plan diff/re-plan, explicit task reuse/supersede, schema-v2 history and v1 compatibility | **Implemented; Release CTest passed in development environment; host acceptance pending.** |
| **M4.7** | Direct local filesystem commands, AI directory/file operations, transactional writes and bilingual guide | **Implemented in this release; host acceptance pending.** |
| M4.8 | Reviewed context compaction and durable AI handoff summaries | Planned. |
| M4.9 | Build/test result records linked to tasks and structured failure feedback | Planned. |
| M5 | Qt 6 desktop UI | Not started; deferred until CLI and persistence behavior stabilize. |

“Implemented in the current baseline” means the feature is present in source. It does not mean every distribution, storage device, filesystem, browser AI or user project has been independently verified.

## 3. M4.6 release scope

### Delivered in source

- Strict `aipa-plan` protocol parser.
- Project ID validation and protocol classification.
- Per-session `task-plan.json` with revision and SHA-256 checksum.
- AI key → local task ID mapping.
- Dependency DAG validation and cycle rejection.
- Ready task calculation.
- Dependency-aware start/complete rules.
- Block/todo reasons and completed-task immutability.
- `/plan` inspection and manual editing commands.
- `/plan import` for a previously validated pending plan.
- `aipa exchange validate/execute` support for task-plan files.
- `/back` automatic plan import and `/back --validate-only` deferred path.
- Task plan Markdown included in bounded AI handoff context.
- `/next` ready-task recommendation.
- `/integrity` task-plan validation.
- Session journal events for plan changes/import.

### Explicitly not delivered

- Automatic shell/build/test execution.
- Automatic task completion inferred from an AI response.
- Cross-session/project dependency graph.
- AI-driven merge of a new plan into an existing graph.
- Task priority/estimate/owner scheduling.
- Model API integration or browser automation.
- GUI.

## 3.1 M4.6.1 release scope

- Staged per-session plan-review files with a canonical SHA-256 checksum.
- `/plan review`, `/plan diff`, `/plan reuse`, `/plan supersede`, `/plan commit`, and `/plan history`.
- Explicit proposal-key-to-local-task mapping; title similarity is suggestion-only.
- `superseded` terminal status for selected unfinished tasks; no task deletion and no superseding completed tasks.
- Dependency safety check prevents leaving an active dependent behind a superseded prerequisite.
- Task-plan schema v2 with an embedded revision event history.
- Schema-v1 compatibility read and schema-v2 rewrite on the first mutation.
- Existing direct import routes remain additive for M4.6 compatibility.

## 3.2 M4.6.1 release limitations

- Reused tasks retain their existing title, note, status and dependency edges; AI-proposed metadata is not silently copied onto them.
- Exact-title comparison is only a suggestion; there is no fuzzy or semantic task matching.
- Review-file mapping choices are persisted separately from the accepted task graph until commit. The commit event records the accepted set.
- The pending Markdown source is retained after a reviewed commit for traceability; committed `plan_id` prevents replay.

## 3.3 M4.7 release scope — local operations and AI collaboration

### Delivered in source

- `aipa fs ls [directory]`: immediate-child directory listing without following symbolic links.
- `aipa fs read <file>`: safe read of indexed UTF-8 text, including line numbers and SHA-256.
- `aipa fs mkdir <directory>`: nested directory creation through PatchService.
- `aipa fs create <file>` and `aipa fs write <file>`: stdin-driven file creation and full-file replacement through PatchService.
- AIPA/1 patch `create_directory` operation with recursive missing-parent expansion.
- AIPA/1 patch `write_file` operation with full-file SHA-256 precondition and backup retention.
- Same-patch directory creation and files within newly created directories.
- Typed AIPA-TXN-2 transaction journal with AIPA-TXN-1 compatibility.
- Child-first empty-directory rollback and refusal to forcibly remove non-empty/replaced directories.
- AI-facing protocol instructions and a complete Chinese/English local operations guide.

### Explicitly not delivered

- Binary file read/write through the new `fs` commands.
- File delete, rename, move, copy, or symbolic-link creation.
- Writes outside the initialized project.
- Arbitrary shell command or script execution from AI.
- Model API integration, browser automation, or unattended AI approval.
- Recursive tree UI; `fs ls` shows immediate children.

## 4. Verification status

### Development automated tests

The expected CTest set has nine entries:

1. `aipa_tests`
2. `recovery_after_journal`
3. `recovery_after_backup`
4. `recovery_after_first_commit`
5. `recovery_before_commit_marker`
6. `recovery_external_modification`
7. `aipa_exchange_cli`
8. `aipa_chat_cli`
9. `aipa_fs_cli`

The M4.6 test coverage includes parser and store checks, DAG constraints, task status transitions, duplicate plan IDs, symlink rejection, plan context export, `/back` import, low-level Exchange routing and delayed import from pending.

M4.6.1 passed 8/8 CTest in each of Release, Debug, ASan and UBSan configurations. M4.7 passed 9/9 CTest in each of Release, Debug, ASan and UBSan configurations (36/36 runs total) on Linux x86_64 / GNU C++ 14.2.0. The versioned source archives are separately checked through clean extraction, Release build, CTest and SHA-256 verification; see `RELEASE.md`.

### User-host acceptance still required

On the user's Manjaro `x86_64` + XFCE/X11 host, run:

- GCC 16.2.1 Release build and CTest;
- Debug, ASan and UBSan build/test if available;
- a real Gemini or ChatGPT `/go -> aipa-plan -> /back -> /plan -> /next` loop;
- a real `aipa-request` source read;
- a small test-project `aipa-patch` preview and explicit apply;
- verification that `.aipa` and source files remain intact after normal exit/restart.

No statement in this file claims those user-host steps have already happened.

## 5. Risk register

| Area | Risk | Current mitigation | Remaining work |
|---|---|---|---|
| Task plan integrity | Manual or partial corruption | Canonical checksum, strict schema, no-follow access, locking and atomic save | Disk-full and power-loss fault injection around every commit window. |
| Plan correctness | Bad or cyclic dependency proposal | Parser validates references and DAG before import | Human-visible plan diff/re-plan when AI proposes an update. |
| Task status truthfulness | AI claims task completed | Only local human command changes status | Link task completion to actual build/test evidence in M4.9. |
| Context size | Large plan crowds out source context | Task plan is rendered into bounded handoff continuity | Reviewed compaction and priority selection in M4.8. |
| Session confusion | Plan applied to wrong project/session | Project ID validation; per-session store | Improve session banner and optional confirmation before switching. |
| Patch write safety | Stale proposal could overwrite newer work | Expected SHA-256, backup, transaction log, Diff review and explicit confirmation | Further power-loss, concurrent editor and unusual filesystem tests. |
| Privacy | Context may contain local paths or secrets | User reviews outgoing bundle; credentials excluded by scanner policy | Selective redaction/export review UI in CLI. |

## 6. Proposed next development sequence

### M4.8 — Context continuity and compaction

- Create a human-reviewable project/session summary from existing notes, decisions, plan state and recent conversation.
- Keep raw conversation and archives unchanged.
- Record summary revision, source journal ranges and checksum.
- Let the user accept, edit or reject the summary.
- Export the accepted summary as the main continuity context; do not silently discard source history.

### M4.9 — Verification workflow

- Add structured local verification records (command allow-list, exit code, selected output, timestamp and source revision).
- Link verification reports to task IDs and Patch IDs.
- Do not execute arbitrary AI shell text; commands must come from a local allow-list or explicit human invocation.
- Feed concise failure reports back through `/send`.

### M5 — GUI

Only after the CLI workflow, task model, storage format and security policy stabilize should a Qt 6 interface be designed. The GUI should be a view/controller over the same application services, not a second implementation of scanning, protocol parsing or patch writing.

## 7. Release decision rules

A milestone can be marked release-ready only when:

1. its design and implementation documents agree with the source;
2. Release, Debug, ASan and UBSan results are recorded for final code;
3. clean archive extraction and build succeed;
4. protocol and safety boundary tests pass;
5. known limitations are documented;
6. user-host acceptance items are explicitly separated from development-environment results.

A test timeout, build interruption or unavailable host environment must be reported as incomplete, not passed.
