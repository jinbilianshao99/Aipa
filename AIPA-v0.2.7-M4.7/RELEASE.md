# AIPA v0.2.7-M4.7 Release

**Runtime version:** `0.2.7-M4.7`  
**CMake project version:** `0.2.7`  
**Platform validated:** Linux x86_64, GNU C++ 14.2.0  
**Status:** Development validation complete; Manjaro host acceptance remains pending.

M4.7 adds project-scoped local filesystem operations and strengthens collaboration between AIPA and browser-based AI. Users can browse directories, read indexed text files, create nested directories, create files, and replace existing text-file content. AI can request local reads through `aipa-request` and propose file/directory changes through `aipa-patch`.

The AI is not directly attached to the local filesystem. The user relays messages between AIPA and the web chat. AIPA executes only constrained protocol operations; it does not run AI-provided shell commands or scripts.

## Main changes

- Added `aipa fs ls [directory]` for immediate-child directory listing without following symbolic links.
- Added `aipa fs read <file>` using the indexed safe UTF-8 reader, with line numbers and SHA-256.
- Added `aipa fs mkdir <directory>` for nested directory creation.
- Added `aipa fs create <file>` and `aipa fs write <file>`; content is read from stdin and mutations use the common PatchService transaction path.
- Added AIPA/1 patch operation `create_directory` with `expected_absent: true`.
- Added AIPA/1 patch operation `write_file` with `expected_sha256` and complete replacement `content`.
- A single AI patch can create missing parent directories and files below those directories.
- Added typed AIPA-TXN-2 journals for file and directory operations. Legacy AIPA-TXN-1 file-only journals remain readable.
- Recovery restores/removes file entries before attempting child-first removal of newly-created empty directories. Non-empty or replaced directories are never forcibly removed.
- Updated AI-facing context instructions and added a complete Chinese/English local operations guide.

## AI collaboration workflow

1. Run `/go <task>` to prepare the current project context for the web AI.
2. Ask the AI to inspect relevant source files; it returns an `aipa-request` block.
3. Paste the complete response into AIPA and run `/back`. AIPA validates and executes the read locally, then produces source content for the next handoff.
4. Ask the AI to return one `aipa-patch` proposal containing focused edits, complete text-file writes, new files, or new directories.
5. Run `/back` to validate and preview the proposal.
6. Run `/approve`, inspect the diff, and enter the exact `APPLY <patch_id>` confirmation.
7. AIPA writes the approved files and records backups/transaction results. The human performs build and test acceptance.

All project writes still require explicit local human approval. AIPA has no direct browser control, model API connection, arbitrary shell execution, or unattended AI approval.

## Safety boundaries and current limits

- All target paths are project-relative. Absolute paths, traversal, hidden paths, `.aipa`, `.git`, sensitive targets and scanner-excluded files are rejected.
- Symbolic links are not followed for file operations; writes use descriptor-relative no-follow checks and PatchService.
- Reads and writes are limited to indexed UTF-8 text files. Binary read/write is not supported by these new commands.
- Existing-file writes require the current SHA-256 and retain a backup.
- Directory/file changes are journaled and rollback is attempted on interruption. Unsafe rollback conditions are retained for manual recovery rather than forcibly deleting non-empty directories.
- File delete, rename, move, copy, link creation, external-project writes, arbitrary shell/script execution, model APIs and browser automation remain unsupported.
- `aipa fs ls` lists immediate children only; a recursive tree view is not included.

## Build and test

```bash
sudo pacman -S --needed base-devel cmake ninja
cmake --preset release
cmake --build --preset release --parallel "$(nproc)"
ctest --preset release --output-on-failure
```

On Debian/Ubuntu, install the equivalent compiler/build packages (`build-essential`, `cmake`, `ninja-build`). The complete bilingual guide is [`docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md`](docs/LOCAL_OPERATIONS_GUIDE_ZH_EN.md).

## Development test matrix

Final source was built and tested on Linux x86_64 using GNU C++ 14.2.0:

| Configuration | CTest result | Notes |
|---|---:|---|
| Release | 9/9 | Optimized build |
| Debug | 9/9 | Debug build |
| ASan | 9/9 | `ASAN_OPTIONS=detect_leaks=1`; no sanitizer findings |
| UBSan | 9/9 | `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`; no sanitizer findings |
| **Total** | **36/36** | Four configurations |

CTest entries: `aipa_tests`, five recovery fault-injection cases, `aipa_exchange_cli`, `aipa_chat_cli`, and `aipa_fs_cli`.

The release ZIP was independently extracted into a clean directory, configured and built with the Release preset, and passed all 9 CTest entries. The TAR.GZ was independently extracted and its source tree compared against the ZIP extraction. Both archive checksums are recorded in `AIPA-v0.2.7-M4.7.sha256` and verified before delivery.

## Host acceptance not yet performed

The development test environment is not the user's Manjaro machine. The following remain to be verified on Manjaro x86_64 / XFCE / X11 with GCC 16.2.1:

- Release build and CTest;
- actual interactive terminal content entry and confirmation;
- a live `/go -> aipa-request -> /back -> aipa-patch -> /back -> /approve` round trip with ChatGPT or Gemini;
- a small real project operation followed by the user's normal build/test process.

These host checks are not claimed as completed by the development-container results.
