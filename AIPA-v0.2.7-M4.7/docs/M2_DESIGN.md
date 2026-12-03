# AIPA M2 — Context Builder

## Scope

M2 converts the M1 project index and current UTF-8 text files into bounded Markdown context bundles suitable for manual transfer into web-based AI chat systems. It does not call a model API, parse AI read requests, or modify project source files.

Before building a context, `ContextService` runs a fresh M1 scan. The builder then reads each selected file relative to the project-root directory descriptor and verifies its SHA-256 against the just-created index. A file changed between scan and read is rejected with `HASH_MISMATCH` rather than silently exported.

## CLI

```bash
# Default project overview: metadata and file inventory, no source bodies
 aipa context build

# Explicit equivalent
 aipa context build --preset overview

# Source and header file bodies
 aipa context build --preset source

# Every eligible indexed text file (subject to the byte limits)
 aipa context build --preset all-text

# Explicit file selection (repeatable)
 aipa context build --file src/main.cpp --file include/app.hpp

# Recursive directory selection
 aipa context build --directory src

# Select by one or more file kinds
 aipa context build --kind source --kind header

# Bound total Markdown and individual part sizes
 aipa context build --preset source --max-bytes 150000 --chunk-bytes 40000

# Bound a single source file independently
 aipa context build --directory src --max-file-bytes 500000
```

`--root <path>` may be supplied with any context command. Without it, AIPA discovers `aipa.toml` from the current working directory and its parents.

### Selection rules

- `overview` is the default. It exports project scan statistics, file-kind counts, top-level directory counts, and the indexed project-relative file inventory. It intentionally does not embed source bodies.
- `source` selects indexed `source` and `header` files.
- `all-text` selects all indexed UTF-8 text files with status `scanned`.
- `--file`, `--directory`, and `--kind` are repeatable. If multiple selector types are supplied, their matches are combined with OR semantics.
- Explicit selectors cannot be combined with `--preset`.
- `--directory src` selects files whose project-relative path starts with `src/`.
- Binary, unreadable, oversized, unsupported-encoding, and non-text files are not embedded. They are recorded in `manifest.json` when selected by an explicit selector.
- The M1 scanner's hard exclusions and ignore rules remain in force. M2 cannot be used to retrieve excluded secret files.

## Byte budgets and chunking

- `context.max_output_bytes` is the default combined byte budget for all generated `context-*.md` files. `--max-bytes` overrides it.
- `context.max_file_bytes` is the default maximum raw source-file size eligible for context export. `--max-file-bytes` overrides it.
- Each generated `context-*.md` is limited by `--chunk-bytes`. The default is `min(max_bytes, 40000)`.
- `max-bytes` and `chunk-bytes` count the exact UTF-8 byte length of the Markdown part files. `manifest.json` is bookkeeping metadata and is not included in this budget.
- Large text files are split on line boundaries. Every section gives an inclusive, one-based line range. A single source line that cannot fit in a chunk is not truncated; the file is recorded as skipped with a reason.
- When `max-bytes` is reached, remaining files or line ranges are explicitly reported in the manifest and CLI output. No partial line is emitted.
- A byte budget is not an exact model-token budget. Different chat models tokenize text differently.

## Output layout

Every invocation creates a unique bundle directory:

```text
.aipa/contexts/<bundle-id>/
├── context-001.md
├── context-002.md
├── ...
└── manifest.json
```

Each Markdown part includes:

- `aipa-context/1` protocol marker;
- project name and stable project ID;
- bundle ID, scan timestamp, and part number;
- instructions for AI consumers;
- project-relative file paths;
- language-aware fenced code blocks;
- source line numbers and SHA-256 values when enabled in config.

Raw file hashes are calculated from the original bytes. For display only, a UTF-8 BOM is omitted and CRLF line endings are normalized to LF. The project files are never modified by M2.

`manifest.json` records the preset/selectors label, budget settings, exact aggregate Markdown byte size, selected/included counts, part names and sizes, represented paths, and skipped-file reasons. The manifest does not contain an absolute project path.

## Safety

- Source files are reopened from the project root using descriptor-relative `openat()` and `O_NOFOLLOW` component by component.
- The final descriptor must refer to a regular file.
- Raw bytes are re-hashed before export and compared with the scan index.
- Bundle output is created under `.aipa/contexts` using directory descriptors and no-follow flags. Generated files use exclusive creation and mode `0600`.
- No arbitrary shell command is executed, and no source file is written.

## Known limits

- Only UTF-8 and UTF-8-BOM files scanned as text by M1 are embedded.
- A file must also pass both `scanner.max_file_size` and `context.max_file_bytes`.
- The overview is inventory-oriented; use `source`, `all-text`, or explicit selectors to provide source bodies.
- Context selection is file/path based. There is no AST, symbol, dependency, or call-graph analysis yet.
- Markdown byte limits do not guarantee a particular token count in any AI chat platform.
- Context bundles are manual exchange artifacts; M2 does not automate browser interaction.
