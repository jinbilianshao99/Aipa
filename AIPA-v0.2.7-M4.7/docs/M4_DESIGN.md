# AIPA v0.2.0 — M4 Design

**Milestone:** M4 — Structured Patch Protocol & Transactional Writer  
**Protocol:** AIPA/1 (read and patch message kinds)  
**Platform:** Linux, C++20 CLI  
**Interaction:** user-mediated exchange with a web Chat; no model API or browser integration

## 1. Goals and non-goals

M4 extends the M3.1 read workflow with a constrained way for a model to propose local source changes. AIPA parses and validates the proposal, renders a preview, and writes only after explicit local confirmation.

M4 does not execute shell commands, scripts, build tools, or model-generated programs. It does not implement delete, rename, arbitrary binary editing, project-external writes, network APIs, or browser automation. GUI work is deferred.

## 2. User workflow

1. AI requests source with `aipa-request`.
2. AIPA reads current project snapshots and returns content plus full-file SHA-256 values.
3. AI reasons over the returned source and proposes one `aipa-patch` block.
4. User saves it under the active session's `from-ai/pending/`.
5. User runs `aipa exchange patch validate <file>`.
6. User runs `aipa exchange patch preview <file>` and inspects the diff.
7. User explicitly confirms with `aipa exchange patch apply <file>` (interactive exact phrase) or `--yes` in a non-interactive context.
8. AIPA commits or rolls back the transaction, archives the request, and publishes the apply result to `to-ai/current/`.
9. User sends the result bundle back to AI. AI must verify `Status: SUCCESS` before assuming the source changed.

## 3. Protocol shape

Every patch request has:

- `protocol`: exactly `AIPA/1`.
- `kind`: exactly `patch`.
- `patch_id`: 1–64 safe ASCII characters; first character must be alphanumeric.
- `project_id`: must match the current project index.
- `summary`: optional string.
- `operations`: non-empty array; at most `writer.limits.max_transaction_files` operations.

Only one operation may target each path in a request.

### 3.1 Replace

```json
{
  "op": "replace",
  "path": "src/example.cpp",
  "expected_sha256": "<64-hex-current-full-file-hash>",
  "expected_text": "unique exact old text",
  "replacement": "new text"
}
```

`expected_text` must be non-empty and occur exactly once in the current indexed UTF-8 text file. `replacement` may be empty, allowing exact text removal without a separate delete operation.

### 3.2 Insert after

```json
{
  "op": "insert_after",
  "path": "src/example.cpp",
  "expected_sha256": "<64-hex-current-full-file-hash>",
  "anchor": "unique exact anchor",
  "content": "\n// inserted text\n"
}
```

The anchor must be non-empty and occur exactly once. Content is inserted immediately after the exact anchor bytes.

### 3.3 Create file

```json
{
  "op": "create_file",
  "path": "include/generated.hpp",
  "expected_absent": true,
  "content": "#pragma once\n"
}
```

The path must not exist, and its parent directory must already exist. New files are created with mode `0644`.

Unknown JSON properties and unsupported operations are rejected. Duplicate JSON object keys are rejected by the shared JSON parser. Markdown accepts exactly one `aipa-patch` fenced block, or a raw JSON object file.

## 4. Safety rules

- Existing targets must be in the current project index, have scanned status, and be UTF-8 text files.
- Existing targets require the current full-file SHA-256 returned by AIPA. The digest is checked against both the current index and a descriptor-relative file read.
- Paths must be project-relative. Absolute paths, `..`, empty/dot components, backslashes, control characters, hidden path components, `.aipa`, `.git`, and root `aipa.toml` are rejected.
- Ignored directory components are rejected.
- Project root and each parent directory are opened without following symlinks; final target opens use `O_NOFOLLOW` and `fstat()` regular-file checks.
- Reads compare file identity/size/mtime/ctime before and after reading.
- A single request can contain only one operation per file.
- All resulting files and aggregate before+after bytes are bounded by local writer limits.
- `writer.require_confirmation` defaults to true. Non-interactive apply requires `--yes`; interactive apply requires the exact phrase `APPLY <patch_id>`.
- `writer.allow_delete`, `writer.allow_rename`, and `writer.allow_outside_project` default to false. Delete/rename are unsupported in M4; external writes remain rejected even if misconfigured true.

## 5. Transaction and recovery

Before replacing a target, AIPA:

1. Acquires a workspace-local advisory `flock` with a timeout.
2. Resolves old incomplete transactions and verifies the new patch again using fresh file snapshots.
3. Writes a request archive, diff, and manifest.
4. Creates a versioned transaction journal in `.aipa/transactions/<patch-id>.txn`.
5. Stores rollback copies under `.aipa/transactions/<patch-id>/`; when enabled, also preserves user-facing backups under `.aipa/backups/<patch-id>/`.
6. Writes replacement bytes to sibling staged files, sets mode, and calls `fsync()`.
7. Commits each file with an atomic directory-entry operation. For existing files, Linux `renameat2(RENAME_EXCHANGE)` is used when available, followed by hashing the displaced old file to detect a last-moment external edit. Unsupported platforms/filesystems use a compare-then-rename fallback.
8. Syncs parent directories and marks the journal committed.
9. Writes `apply-result.md` and `apply-result.txt`, then removes temporary transaction material while keeping permanent backups and audit archive.

If a multi-file commit fails partway through, AIPA attempts reverse recovery using the journal. Recovery restores an existing file only if its current hash equals the patch's new hash; a file edited independently after the interruption is left untouched and the transaction is marked for manual recovery. A created file is removed only if its contents still match the hash generated by the patch.

`aipa patch recover [patch-id]` invokes recovery. It never guesses or overwrites a file whose content no longer matches the transaction journal.

## 6. Files and exchange publication

Patch audit data is stored under `.aipa/patches/<patch-id>/`:

- `request.md`
- `request.sha256`
- `preview.diff`
- `manifest.json`
- `apply-result.txt` (after commit)
- `apply-result.md` (after commit)

Exchange-mode apply processes the pending request and publishes a new `patch_result` package containing:

- `apply-result.md`
- `preview.diff`
- `patch-manifest.json`
- the package-generated `00-README.md` and `manifest.json`

The previous `to-ai/current/` package is archived under history. The original request is moved to `from-ai/processed/` only after the patch commit and result publication succeed.

## 7. CLI

```text
aipa patch validate <patch.md|patch.json> [--root <project>]
aipa patch preview <patch.md|patch.json> [--root <project>]
aipa patch apply <patch.md|patch.json> [--yes] [--root <project>]
aipa patch history [--root <project>]
aipa patch show <patch-id> [--root <project>]
aipa patch recover [patch-id] [--root <project>]

aipa exchange patch validate <pending-patch.md> [--root <project>]
aipa exchange patch preview <pending-patch.md> [--root <project>]
aipa exchange patch apply <pending-patch.md> [--yes] [--root <project>]
```

## 8. Default writer settings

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

Missing keys in older `aipa.toml` files receive these defaults.

## 9. Acceptance criteria

- Valid patch proposals parse; malformed fences, invalid JSON, duplicate keys, unknown fields, unknown operations, wrong project ID, unsafe paths, and stale hashes are rejected.
- Validate and preview do not modify project source files.
- Exact replacement, unique-anchor insertion, and absent-file creation produce deterministic results.
- Ambiguous old text or anchors are rejected.
- Apply without explicit confirmation cannot write.
- Existing files have verifiable backup copies when backups are enabled.
- Create operations cannot overwrite an existing path.
- A partial multi-file failure can be recovered without overwriting independently changed targets.
- Patch result and diff are published as an exchange turn; pending request archival occurs only after successful publication.
- M0–M3.1 test suites and command compatibility remain intact.
