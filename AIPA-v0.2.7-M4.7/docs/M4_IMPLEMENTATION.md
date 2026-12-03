# AIPA v0.2.0-M4 Implementation Notes

## Implemented modules

### Protocol

- `include/aipa/protocol/patch_request.hpp`
- `include/aipa/protocol/patch_request_parser.hpp`
- `src/protocol/patch_request_parser.cpp`
- `MarkdownExtractor::extract_aipa_patch()`

The parser supports a single `aipa-patch` fence and raw JSON input. It rejects unknown fields and unsupported operation names. The shared JSON parser rejects duplicate keys.

### Patch service

- `include/aipa/application/patch_service.hpp`
- `src/application/patch_service.cpp`

`PatchService::prepare()` validates the project identity, safe paths, index eligibility, current source bytes, hashes, unique matching text/anchors, file counts, and byte limits. It returns a plan and preview diff without writing project source files.

`save_preview()` archives the exact request fingerprint, diff, and manifest. `apply()` requires explicit confirmation by default, revalidates files, journals the transaction, stores rollback material, stages sibling files, atomically publishes updates, and records a human/machine-readable result. `recover()` processes incomplete journals and refuses to overwrite a target whose current hash differs from the expected old/new transaction state.

### Exchange integration

`aipa exchange patch validate|preview|apply` uses the active session's `from-ai/pending/` inbox. Before an exchange apply, the diff is checked against the configured bundle size with a metadata reserve. On success it publishes `apply-result.md`, `preview.diff`, and `patch-manifest.json` as a new `patch_result` bundle, then archives the processed request.

### Model-facing instructions

The generated `aipa-instructions.md` now describes both `aipa-request` and `aipa-patch`, the required expected hashes, supported operations, explicit confirmation boundary, and the requirement to inspect an apply-result bundle before assuming a patch succeeded.

## Build and tests

```bash
cmake --preset release
cmake --build --preset release --parallel 4
ctest --preset release --output-on-failure

cmake --preset debug
cmake --build --preset debug --parallel 4
ctest --preset debug --output-on-failure

cmake --preset asan
cmake --build --preset asan --parallel 2
ctest --preset asan --output-on-failure

cmake --preset ubsan
cmake --build --preset ubsan --parallel 2
ctest --preset ubsan --output-on-failure
```

## Security / scope boundaries

- No shell, command, script, network, browser, or model API execution.
- No delete, rename, arbitrary binary writes, or project-external writes.
- Existing-file updates require a current SHA-256 and exact unique matching text or anchor.
- New-file parent directories must already exist.
- Explicit local confirmation is required by default.
- Transaction recovery is hash-guarded; conflicting external edits require manual intervention.

## Platform validation

The release package is built and tested in the build container on Linux x86_64. It is not a claim that the user's Manjaro host with GCC 16.2.1 has already been tested; that final toolchain verification must be done on the target machine.

## Verification snapshot

Verified in this Linux x86_64 build container with GCC 14.2.0:

| Configuration | CTest result |
|---|---:|
| Release | 2/2 passed |
| Debug | 2/2 passed |
| AddressSanitizer | 2/2 passed |
| UndefinedBehaviorSanitizer | 2/2 passed |

The `aipa_tests` executable reports 196 passing assertions. The second CTest runs the end-to-end Exchange CLI flow, including inbox patch validation, diff preview, refusal to apply non-interactively without explicit confirmation, confirmed apply, backup creation, processed-request archival, and publication of a patch-result bundle.

GCC 14/16 may emit a known libstdc++ `std::variant` false-positive `-Wmaybe-uninitialized` diagnostic for the existing JSON value implementation. The build suppresses only this diagnostic for `json_value.cpp`; strict warnings remain enabled for the rest of the project. GCC 16.2.1 on the user's Manjaro host still requires local verification.


## M4-fix1 test harness correction

The no-confirmation CLI regression explicitly redirects stdin from `/dev/null`. This makes the intended non-interactive behavior deterministic when CTest is launched from an interactive shell; without this redirection, `isatty(STDIN_FILENO)` can be true and the test can wait for a human confirmation until its CTest timeout.
