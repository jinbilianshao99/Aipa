# AIPA M3 — AI Read Request Protocol and Execution

## Scope

M3 adds a model-independent, file-based interaction loop for web Chat systems. AI produces an `aipa-request` JSON object in a Markdown fenced block; AIPA validates it against the current project scan, reads only indexed UTF-8 text files and requested one-based inclusive line ranges, then emits a bounded Markdown response bundle and JSON manifest.

M3 does not provide network access, browser automation, shell execution, AI API integration, or project file modification.

## CLI

```bash
# Validate a request without returning source content
 aipa request validate request-0001.md

# Execute the request
 aipa request execute request-0001.md

# Tighten local limits for this execution (cannot raise configured limits)
 aipa request execute request-0001.md --max-bytes 30000 --chunk-bytes 20000

# Inspect stored request results
 aipa request history
 aipa request show read-20261202-0001
```

`--root <path>` is accepted by all request commands. Request input may be either a raw JSON object or a Markdown document containing exactly one fenced block labelled `aipa-request`. The request input must be a regular, non-symlink file and must not exceed `reader.max_request_bytes`.

## AI instructions in context bundles

When building a context bundle, pass `--include-instructions` to add `aipa-instructions.md` alongside the context parts:

```bash
aipa context build --preset overview --include-instructions
```

The companion file contains the current project ID, the AIPA/1 read-only interaction rules, and an example `aipa-request` block. It is generated from the freshly scanned project index, included in the bundle manifest, and counted against the context total and chunk byte budgets. The example path is illustrative; the model must select actual project-relative paths from the supplied inventory.

## AIPA Protocol v1 read request

```aipa-request
{
  "protocol": "AIPA/1",
  "kind": "read",
  "request_id": "read-20261202-0001",
  "project_id": "aipa-project-id-from-context",
  "budget": {"max_output_bytes": 40000},
  "files": [
    {
      "path": "src/network.cpp",
      "expected_sha256": "64-lowercase-or-uppercase-hex-characters",
      "ranges": [
        {"start_line": 1, "end_line": 80},
        {"start_line": 150, "end_line": 190}
      ]
    }
  ]
}
```

Rules:

- Only `protocol: AIPA/1` and `kind: read` are supported.
- Unknown JSON object fields and duplicate keys are rejected.
- Exactly one `aipa-request` fenced block is allowed in a Markdown answer. Raw JSON input is also supported.
- `request_id` is 1–64 ASCII characters, starts with a letter or digit, and then contains only letters, digits, dot, underscore, or hyphen.
- `project_id` must match the current project.
- Paths are project-relative, use `/` separators, and may not contain absolute roots, `.`/`..`, control characters, backslashes, or `.aipa` as the first component.
- A file may appear only once. Ranges must be sorted, one-based, inclusive, and non-overlapping.
- `expected_sha256`, when supplied, is always enforced. It cannot be disabled in configuration.
- Only indexed UTF-8 text files with current scanner status `scanned` can be returned.

## Safety and consistency

- Every request execution performs a fresh M1 scan first. This refreshes project identity and file hashes immediately before request validation.
- The reader opens files relative to the project-root directory descriptor using `openat()` and `O_NOFOLLOW` for every path component. Symlinks are refused.
- The final descriptor must refer to a regular file.
- File size is checked before and during reading. The reader compares `fstat()` metadata before and after the read to detect concurrent modification.
- SHA-256, line splitting, selected ranges, and returned text all derive from one immutable in-memory file snapshot. The snapshot hash is checked against both the fresh M1 index and the AI-provided expected hash (when supplied).
- Project code is never modified. Response output is written with exclusive file creation, mode `0600`, a temporary directory, and a no-replace atomic directory rename.
- AI cannot request arbitrary shell execution, read `.aipa`, access a path outside the project, or raise local byte/count limits.

## Limits

The `[reader]` settings in `aipa.toml` control hard local limits:

| Setting | Default |
|---|---:|
| `max_files` | 100 |
| `max_ranges` | 50 |
| `max_output_bytes` | 50,000 |
| `max_chunk_bytes` | 40,000 |
| `max_file_bytes` | 1,048,576 |
| `max_request_bytes` | 262,144 |
| `max_total_lines` | 20,000 |
| `max_total_read_bytes` | 10,485,760 |

Effective output budget is the minimum of the local config, CLI override (when present), and AI request budget (when present). CLI and AI values can only tighten local limits. The Markdown summary and response parts count toward `max_output_bytes`; `manifest.json` and the locally preserved `request.md` do not. Both `summary.md` and every `response-NNN.md` are bounded by `max_chunk_bytes`.

The implementation does not silently truncate requests. A request that cannot be returned completely within the output budget fails with `OUTPUT_BUDGET_EXCEEDED`. Per-file failures can produce a `PARTIAL` response if other files succeeded. If no file succeeds, the response is `FAILED` and contains a summary but no source parts.

## Response bundle

Each request is stored under:

```text
.aipa/responses/<request_id>/
├── request.md
├── summary.md
├── response-001.md
├── response-002.md
└── manifest.json
```

`request.md` preserves the original input. `summary.md` reports request and per-file statuses. Response parts include the project ID, request ID, path, SHA-256, original line numbers, and language-aware Markdown code fences. The fence length is expanded when source text itself contains backticks or tildes.

The manifest records the raw request SHA-256, counts, statuses, returned ranges, response part names, and exact part sizes. No absolute project path is exported.

## Duplicate request IDs

- Repeating the same `request_id` with byte-identical input reuses the existing response bundle without executing the file-read operation again. The CLI still performs a fresh M1 scan before validation so the project identity and index are current.
- Reusing the ID with different input bytes returns `DUPLICATE_REQUEST_ID`.
- A new execution requires a new request ID. A separate `--rerun` mechanism is intentionally not included in M3.

## Configuration

M3 adds these `[reader]` entries; older M0–M2 configuration files remain valid because missing keys receive defaults:

```toml
[reader]
max_ranges = 50
max_files = 100
max_output_bytes = 50000
max_chunk_bytes = 40000
max_file_bytes = 1048576
max_request_bytes = 262144
max_total_lines = 20000
max_total_read_bytes = 10485760
```

## Known limits

- The protocol currently accepts read requests only; structured patch proposals belong to M4.
- The reader uses the M1 scanner's indexed-file eligibility and does not bypass ignore or secret-file exclusions.
- Only UTF-8 and UTF-8-BOM files are supported.
- Line-oriented reading uses the scanner's line-count convention: a final newline does not create an additional empty line.
- Byte limits are not exact AI token limits.
- `request validate` performs a fresh scan and validates protocol structure/project identity; file-level eligibility and read outcomes are fully determined during `request execute`.
