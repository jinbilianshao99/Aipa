# AIPA M1 — Project Scanner

## Scope

M1 adds a read-only project scanner and metadata exports. It does not read source contents into AI contexts and does not modify project files. Those responsibilities belong to later milestones.

## CLI

```bash
aipa scan
aipa scan --full
aipa scan --root /absolute/path/to/project
```

A scan always performs a full traversal in M1; `--full` is accepted as an explicit future-compatible flag. When `--root` is omitted, AIPA discovers `aipa.toml` from the current directory and its parents.

## Output

```text
.aipa/
├── index/
│   └── project-index.json
└── exports/
    ├── project-map.md
    └── file-list.md
```

`project-index.json` is the machine-readable inventory. The Markdown exports are presentation-oriented and intentionally omit source contents. The Markdown project map uses project-relative paths and does not disclose the user's absolute home directory.

## File metadata

Each indexed regular file records:

- project-relative path;
- file kind and scan status;
- byte size and POSIX modification timestamp in nanoseconds;
- UTF-8 / UTF-8-BOM / binary / unsupported / not-read classification;
- line count for supported text files;
- SHA-256 when contents were read within the configured size limit.

Files above `scanner.max_file_size` remain in the index as `too_large`, but their content is not read and no content hash is emitted. Binary files are hashed but never treated as text. Invalid UTF-8 without a binary signature is marked `unsupported_encoding`.

## Ignore policy

The scanner applies the following rules:

1. `.aipa/` is always excluded.
2. Configured `scanner.ignore.directories` and `scanner.ignore.files` patterns are applied.
3. A root-level `.gitignore` is read when it is a regular, non-symlink file no larger than 256 KiB.
4. Hidden path components are excluded when `scanner.include_hidden = false`.
5. Credential-oriented hard exclusions are always applied: `.env`, `.env.*`, `*.pem`, `*.key`, `id_rsa`, `id_ed25519`, `credentials.json`, and `secrets.*`.
6. Symbolic links are never indexed or traversed.

The `.gitignore` implementation is a deliberately documented subset: `*`, `?`, `**`, leading `/`, trailing `/`, comments, and `!` file re-inclusion. Escaped patterns and nested `.gitignore` files are not supported. A negation cannot re-include a child beneath a directory that has already been pruned. Hard exclusions and hidden-file policy cannot be overridden by `.gitignore`.

## Safety

The scanner traverses the project without following directory symlinks. File reads use a project-root directory descriptor and component-by-component `openat()` with `O_NOFOLLOW`, followed by `fstat()` validation that the target is a regular file. This narrows symlink traversal and path replacement risks compared with opening a concatenated absolute pathname.

Index and Markdown outputs are written to temporary sibling files and renamed into place. Output directories must already exist and are created by `aipa init`.

## SHA-256

M1 includes a small self-contained SHA-256 implementation to avoid adding an external crypto dependency to the Manjaro build. It is checked against the standard empty-string and `abc` test vectors.

## Known limits

- No incremental scan or persistent cache.
- No per-directory `.gitignore` processing.
- No content extraction, symbol analysis, dependency graph, or language server integration.
- The scanner does not promise a filesystem-wide point-in-time snapshot if files are concurrently modified during a scan.
- A metadata-only scan of files above the configured size limit cannot produce a content hash.
