# Changelog

## 0.3.0

- Added bounded literal project search through `aipa executor search`.
- Added the machine-readable `aipa executor describe|context|search|read|preview` commands, with AIPA/1 requests on stdin and a versioned JSON result on stdout.
- Kept patch approval in the existing apply command. Serialized preview archive publication with the patch writer lock.
- Validated read IDs at the response store and reused the published result when identical reads race.
- Added static Linux/WSL 2 packaging with a SHA-256 checksum and separated active fault-injection tests from production builds.

## 0.2.7-M4.7

- Added direct `aipa fs ls|read|mkdir|create|write` local project commands.
- Extended AIPA/1 `aipa-patch` with `create_directory` for recursive, transactional directory creation and `write_file` for SHA-256-guarded full-file replacement.
- Allowed one patch to create nested directories and new files beneath those directories.
- Upgraded transaction journals to typed `AIPA-TXN-2` entries while retaining `AIPA-TXN-1` recovery compatibility.
- Added child-first empty-directory rollback and recovery-required handling for directories that are no longer empty or have been replaced.
- Routed direct CLI writes through the same PatchService preview, confirmation, backup and transaction path used by AI-proposed patches.
- Updated AI context instructions and added a Chinese/English operations guide.
- Added unit, crash-recovery, and CLI integration tests for local and AI-assisted filesystem operations.

## 0.2.6-M4.6.1

- Added staged plan review with proposal/current-plan comparison and exact-title suggestions that never auto-select reuse.
- Added explicit `/plan reuse`, `/plan supersede`, and `/plan commit` operations for reviewed re-planning.
- Added the terminal `superseded` state for unfinished tasks while retaining task rows and stable local IDs; completed tasks remain immutable.
- Added protection against superseding a prerequisite while leaving an active dependent stranded.
- Upgraded task-plan persistence to schema v2 with a canonical SHA-256-protected revision event history; schema-v1 M4.6 files remain readable and upgrade on mutation.
- Added `/plan history`, checksummed review records, CLI/unit regression tests, M4.6.1 design and implementation documentation.
- Preserved M4.6 append-only import routes for compatibility; they do not implicitly reconcile or supersede tasks.

## 0.2.5-M4.6

- Added the strict `aipa-plan` proposal protocol for AI-generated task breakdowns.
- Added per-session dependency-aware task plans with revisions, canonical SHA-256 integrity checks, bounded storage, no-follow file access, locking and atomic persistence.
- Added AI-key to local task-ID mapping, DAG validation, cycle rejection, ready-task calculation and prerequisite-aware task status transitions.
- Added `/plan import`, task management commands and ready-task recommendations through `/next`.
- Extended `/back` and low-level `aipa exchange validate/execute` to route task-plan proposals. A validate-only plan can be imported later from pending.
- Added task-plan rendering to bounded AI handoff context and plan integrity validation to `/integrity`.
- Kept plan proposals metadata-only: no shell execution, no source write, and no Patch approval bypass.

## 0.2.4-M4.5

- Added one-command `aipa init --chat` onboarding and bare `aipa` active-session resume.
- Added `/go`, `/back`, and `/approve` shortcuts while retaining low-level commands.
- Preserved human approval for all project file writes and refused to guess when multiple patches are pending.

## 0.2.3-M4.4.1

- Added structured per-session task state, immutable task checkpoints, conversation journal rotation and integrity checks.
