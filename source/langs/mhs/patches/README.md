# Local patches to vendored MicroHs

Every `.diff` here is applied at build time to a copy of
`source/thirdparty/MicroHs`, and the compiler is rebuilt from the result. The
vendored tree itself is never modified.

This costs one self-compile of the compiler, measured at 7.2s with the JIT
(`+RTS -j`) plus the `cc` of the generated C. It is cached: the step reruns only when a patch, `bin/mhs`, or
`mhs-patch-xffi.py` changes. `-DMHS_PATCH_MHS=OFF` skips it and links upstream's
committed `generated/mhs.c` instead.

`runtime/` holds patches to the C runtime, `src/runtime/`. CMake copies the
runtime into the build tree at configure time and applies them there, so the
`psnd` binary and the runtime that `mhs -o` links against both get them. They
cost nothing at build time and need no compiler rebuild. They keep
upstream-relative paths and are applied with `-p3`.

Patches are applied with `patch -p1 -s -N -t -F0`. No fuzz, so a patch whose
context has drifted fails the build rather than landing in the wrong place; no
reversal, so an already-applied patch is refused rather than undone.

## Applied

### `0001-interactive-run-and-print.diff`

At the prompt, an expression of type `IO Bool` or `IO Int` fails instead of
running:

```
mhs> midiInit
no location: error: no instance for (Show (IO Bool))
```

`PrintOrRun` has an instance for `IO ()` and one for `Show a`, and `IO Bool`
matches neither. The patch compiles such a line a second time as
`(line) >>= print`, and reports the original error if that fails too. Genuine
type errors are unaffected.

This matters here because most of psnd's MIDI API returns a value: `midiInit`,
`midiListPorts`, `midiIsOpen`, `midiRandom`, `midiRecordStop`,
`midiRecordCount`, `midiRecordActive`. Without it, none of them can be typed
bare at the prompt.

The instance that would fix this properly is commented out in
`lib/System/IO/PrintOrRun.hs` upstream, still so at 0.18.8.0. Enabling it
against 0.16.5.0 built, but the prompt then reported `Multiple constraint solutions for: PrintOrRun (IO
Bool)`, so that route is closed until instance resolution improves.

Sent upstream; drop this file when it lands.

### `0002-refresh-cache-on-change.diff`

Saves the cache when a module changed, and only then, with LZ77. It also
drops cached modules the current program does not use, whose instances could
clash with its own. `mhs_cache.c` can then always pass `-C`. Upstream alternatives
fall short: plain `-C` rewrites the cache on every run, and `-CR` never saves an
edit.

`-DMHS_PATCH_MHS=OFF` builds and the standalone `mhs-midi` variants use the
unpatched compiler. They still pass `-CR` on a warm cache.

Not sent upstream.

`runtime/` is empty at 0.18.8.0. Its one patch, `0001-free-lzma-read-buffer.diff`,
fixed a leak in a decompressor that upstream has since replaced with a streaming
one.

## Not applied

Two other patches were written against 0.16.5.0. psnd already avoids what they
fix, from its own side, so carrying them here would only add a second mechanism:

| patch | what it fixes | why psnd does not need it |
|-|-|-|
| `patch-mhs-skip-loaded-packages.diff` | `-p` appends another copy of each package per run | `repl.c` passes `-p` only when the cache is cold |
| `patch-mhs-validate-file-arg.diff` | a module named by path is never invalidated, so edits are ignored | `repl.c` passes the module name and `-i`, which validates correctly |

Rechecked at 0.18.8.0: the first problem remains, the second is fixed upstream.

`0002` replaces a third, `patch-mhs-skip-unchanged-cache.diff`.

## On a version bump

Re-check each applied patch against the new tree before bumping:

```sh
cd source/thirdparty/MicroHs
for p in ../../langs/mhs/patches/*.diff; do patch -p1 -F0 --dry-run < $p; done
```

A patch that no longer applies has either been taken upstream, in which case
delete it, or needs rebasing against the new source.
