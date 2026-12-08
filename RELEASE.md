# AIPA 0.3.0

AIPA provides a versioned JSON subprocess interface for local project work.
Read operations produce bounded response bundles. Patch proposals produce a diff
and an archived request for review with the existing approval workflow.

The release archive targets Linux and Windows through WSL 2. Install and usage
instructions are in the [executor guide](docs/EXECUTOR_GUIDE.md). The archive
contains a static Linux executable. Build on the target CPU architecture.

## Build and package

Use CMake 3.20 or newer, Ninja, a C++20 compiler with static C and C++ runtime
libraries for the package preset, and Python 3 for the CLI contract tests.

```bash
cmake --preset package
cmake --build --preset package --parallel
ctest --preset package --output-on-failure

cmake --preset debug
cmake --build --preset debug --parallel
ctest --preset debug --output-on-failure

cpack --config build-package/CPackConfig.cmake -B build-package
(cd build-package && sha256sum -c aipa-0.3.0-linux-*.tar.gz.sha256)
```

Publish the resulting `.tar.gz` and its `.sha256` together. The package test run
exercises the production executable and JSON contract. The debug run also enables
transaction fault injection and recovery checks. Build without tests with
`-DAIPA_BUILD_TESTS=OFF` if Python is unavailable.

## Windows release acceptance

From a Windows host, open a WSL 2 distro matching the archive architecture.
Extract the archive inside the distro, check `aipa --version`, and run the JSON
contract test against the extracted binary with
`python3 tests/cli_executor_test.py /path/to/extracted/bin/aipa`.
This exercises project initialization, context, bounded reads, patch preview, and
the separate approval step on the distro's Linux filesystem.

See [the M4.7 release record](docs/history/M4.7_RELEASE.md) for historical compatibility
and prior milestone verification.
