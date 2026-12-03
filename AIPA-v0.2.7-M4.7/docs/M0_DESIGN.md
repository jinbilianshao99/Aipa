# AIPA M0 Design Notes

## Purpose

M0 establishes a compilable, testable C++ foundation. It is not yet the project scanner or AI file-operation engine.

## Layer boundaries

- **CLI:** argument parsing and human-readable output only.
- **Application (future):** coordinates project scanning, context building, reading, and patch application.
- **Domain:** project configuration, project identity, index records, requests, and patch operations.
- **Infrastructure:** filesystem operations, TOML/JSON serialization, hashing, and logging.

The CLI must not become the owner of business logic. The future Qt GUI should call the same application services as the CLI.

## M0 components

- `Error` / `Result<T>`: explicit error propagation without requiring exceptions for normal control flow.
- `ProjectConfig`: loads and validates `aipa.toml`; missing optional settings use safe defaults.
- `ProjectRoot`: initializes a project, opens an initialized project, discovers a project by walking parent directories, and performs baseline relative-path validation.
- CLI: `init`, `info`, and `config`.

## Configuration policy

The project configuration schema starts at version 1. M0 accepts `project.root = "."`; nested roots are deliberately deferred until the project-root model is extended and tested. To keep M0 dependency-free, the internal parser accepts the TOML subset used by AIPA: ordinary tables, single-line or multi-line arrays of basic strings, basic strings with common escapes, booleans, and non-negative decimal integers. It is not a complete TOML 1.0 parser. The parser is encapsulated behind `ProjectConfig::load()` so it can be replaced by toml++ without changing the rest of the application.

Sensitive file defaults and writer safety defaults are conservative. Deletion and rename are disabled. Confirmation and backup are enabled.

## Filesystem safety boundary

M0 rejects lexical parent traversal, absolute paths, and symlinks encountered during relative path validation. This check is not race-free: a path could be replaced between validation and later access. No file writer exists in M0. M1 subsequently moved scanner reads to descriptor-relative Linux APIs with no-follow semantics. M2 uses the same approach for context file reads and output bundles.

## Implemented follow-up: M1 scanner

The scanner milestone was implemented in `docs/M1_DESIGN.md`. Security-sensitive scanner and context reads use descriptor-relative Linux APIs with no-follow semantics.

### Original M1 implementation objectives

1. Add `FileEntry`, `FileKind`, and `ProjectIndex`.
2. Implement an ignore matcher with a documented Git-ignore-compatible subset.
3. Traverse without following symlinks.
4. Classify regular files, detect binary/UTF-8 text, and enforce size limits.
5. Compute SHA-256 for eligible files.
6. Persist `project-index.json` atomically.
7. Generate `project-map.md` and `file-list.md`.
8. Add fixture-based scanner tests, including symlink and excluded-file cases.
