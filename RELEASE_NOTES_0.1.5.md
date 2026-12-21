# uvrpc 0.1.5

Unreleased. 29 commits since v0.1.4. `CHANGELOG.md` has the grouped list; every
line there names a commit.

## Highlights

- **clang is a supported compiler in practice, not just on paper**: 77 sources
  had no final newline, the log macros used a GNU variadic extension, and the
  C++ standard was never declared (`338a9ec`). The clang build now passes the
  whole suite.
- **`uvrpc_config_set_address()` keeps the old address when the new one cannot
  be allocated** (`9936bba`).
- **The test and documentation debt from the 0.1.4 review is paid down**: the
  API index is checked against the headers by ctest, the Python parser tests
  run in ctest, and the test/example READMEs now name commands that exist.

## Verification

```bash
./scripts/release_check.sh
```

runs the suite, a valgrind sample, the docs build and prints the hash.

Hardening runs on this tree: ASan 291/291, UBSan 288/288, TSan 290/291 (the one
failure is libuv's own atomics, no uvrpc frames), 30-minute codec fuzz with
259.7M executions and no crash, and the uvhttp consumer integration.

## Docs

- API reference: https://adam-ikari.github.io/uvrpc/api-reference/
- Build and install: https://adam-ikari.github.io/uvrpc/build-install
