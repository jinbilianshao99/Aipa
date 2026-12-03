# AIPA source package AIPA-v0.2.0-M4-fix1

This is a test-harness correction to the M4 source package. The runtime version remains `0.2.0-M4` and the CMake project version remains `0.2.0`; `M4-fix1` is only the source/test-harness label. The interactive confirmation guard in the CLI is unchanged.

## Fix

The `aipa_exchange_cli` CTest includes a case that intentionally invokes patch apply without `--yes` to verify that non-interactive execution is refused. The test previously inherited CTest's stdin. When CTest was launched from an interactive terminal, the child process could see a TTY and wait for the exact `APPLY <patch_id>` confirmation, causing the test to time out.

The test now redirects that command's stdin from `/dev/null`, making the non-interactive behavior deterministic regardless of whether CTest itself inherits a terminal.

## Application version

The source of truth for the runtime string is `include/aipa/core/version.hpp`, which defines `0.2.0-M4`; all runtime references use that constant. CMake keeps `0.2.0` only as the build project version. The AIPA executable still reports `0.2.0-M4`; `fix1` identifies the corrected source package and test harness, not a version, protocol, or data-format change.
