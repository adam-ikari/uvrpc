# Releasing uvrpc

What a release takes, in the order that worked for v0.1.4. Steps marked
*(maintainer)* need credentials or a decision that is not a worker's.

## 0. Before anything

- The tree is clean and the suite is green: `./scripts/release_check.sh` from a
  fully built `build/`.
- One build directory at a time: all build directories share `dist/`, so
  `rm -f dist/lib/libuvrpc*` before switching configurations (see the project
  brain, `one-dist-dir-many-configs`).

## 1. Version and changelog

- `project(uvrpc VERSION x.y.z ...)` in `CMakeLists.txt` is the version being
  prepared. It matches the latest tag except between a release and the next one.
- Add the release's section at the top of `CHANGELOG.md`, aggregated from
  `git log v<previous>..HEAD` -- every line should name a commit that is in
  that range.
- Keep the README version badge on the latest *published* release until the new
  tag exists on the remote.

## 2. Verify

```bash
./scripts/release_check.sh        # ctest + valgrind sample + hash
```

The suite must be fully green and the hash must be the commit you are about to
tag. `-dirty` in the hash means uncommitted tracked changes.

## 3. Tag *(maintainer)*

```bash
git tag -a vx.y.z -m "uvrpc x.y.z" HEAD
git push origin main              # main first: the tag must point into it
git push origin vx.y.z
git ls-remote origin refs/heads/main 'refs/tags/vx.y.z^{}'
```

The push is the irreversible step; everything above is local and reversible.

## 4. Release asset *(maintainer)*

The published asset for v0.1.3 was `uvrpc-0.1.3-linux-x86_64.tar.gz` containing
`include/`, `libuvrpc.a`, `libuvrpc_full.a` and `libuvrpc.so.0.1.3`, with a
sha256 recorded in the release notes and checked against a download. The
artifacts come from a clean static build; the merged archive is the one to
smoke-test, because it is the self-contained artifact:

```bash
cat > /tmp/full_smoke.c <<'EOF'
#include <stdio.h>
#include "uvrpc.h"
int main(void) { printf("%s\n", uvrpc_strerror(0)); return 0; }
EOF
cc -Iinclude -Ideps/libuv/include -o /tmp/full_smoke /tmp/full_smoke.c \
   dist/lib/libuvrpc_full.a -lpthread -lm -lrt -ldl && /tmp/full_smoke
```

## 5. Afterwards

- `cmake --install build --prefix <prefix>` is the consumer path; check it with
  `find_package(uvrpc CONFIG)` and `pkg-config --cflags --libs uvrpc`.
- After the tag exists, the version in `CMakeLists.txt` matches it again. The
  next release bumps the version together with its CHANGELOG section.
