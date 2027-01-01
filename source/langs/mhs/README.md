# MHS - Micro Haskell MIDI Integration

MHS (Micro Haskell) is a lightweight Haskell implementation integrated into psnd for music programming. It provides a fast-starting, self-contained Haskell environment with MIDI support.

## Overview

The MHS integration supports two modes:

1. **psnd Integration** - MHS embedded into the psnd binary with VFS (Virtual File System)
2. **Standalone Binaries** - Independent mhs-midi executables for development/testing

## Quick Start

```bash
# Start interactive REPL
psnd mhs

# Run a Haskell file
psnd mhs -r myfile.hs

# Compile to executable
psnd mhs -oMyProg myfile.hs

# Show help
psnd mhs --help
```

## Available Modules

The following MIDI modules are available:

| Module | Description |
|--------|-------------|
| `Midi` | Low-level MIDI I/O (ports, note on/off, control change) |
| `Music` | High-level music notation (notes, chords, sequences) |
| `MusicPerform` | Music performance/playback |
| `MidiPerform` | MIDI event scheduling |
| `Async` | Asynchronous operations |

## Build Configuration

### CMake Options

| Option | Default | Description |
|--------|---------|-------------|
| `ENABLE_MHS_INTEGRATION` | ON | Enable MHS in psnd binary |
| `MHS_EMBED_MODE` | PKG_ZSTD | Embedding mode (see below) |
| `MHS_ALLOW_UNCOMPRESSED` | OFF | Allow the disabled `PKG` and `SRC` modes |
| `MHS_ENABLE_COMPILATION` | ON | Enable -o compilation support |
| `BUILD_MHS_STANDALONE` | ON | Build standalone mhs-midi executables |
| `BUILD_MHS_PKG_VARIANTS` | OFF | Build package-based standalone variants |

### Embedding Modes (MHS_EMBED_MODE)

Use `PKG_ZSTD`, the default. `PKG` and `SRC` are disabled: selecting one stops the configure step unless `MHS_ALLOW_UNCOMPRESSED=ON`.

| Mode | First run | Later runs | Binary Size | Description |
|------|-----------|------------|-------------|-------------|
| `PKG_ZSTD` | ~1s | ~0.5s | ~9.8MB | Precompiled packages + zstd (default, recommended) |
| `PKG` | ~1s | ~0.5s | ~20.6MB | Disabled. Precompiled packages, no compression |
| `SRC_ZSTD` | **~9s** | ~0.5s | ~9.1MB | Compressed .hs sources |
| `SRC` | **~9s** | ~0.5s | ~21.2MB | Disabled. Uncompressed .hs sources |

Measured on Apple Silicon with the default build type (`RelWithDebInfo`), running a small program. A `Release` build is ~1MB smaller.

`SRC_ZSTD` saves ~0.7MB (7%) over `PKG_ZSTD`. `PKG` and `SRC` add ~11MB and start no faster.

`SRC` and `SRC_ZSTD` compile the MicroHs libraries on the first run and cache the result. All programs share that cache, so a new program does not repeat the ~9s. These do:

- a new or rebuilt `psnd`
- different compiler flags, such as `-D` or `-i`; each set has its own cache
- a deleted cache, by hand or by psnd's cleanup (30 days unused, or over 50MB in total)

If psnd has no writable cache folder, every run takes ~9s. Use `PKG_ZSTD` for CI jobs and containers that start with an empty cache.

### Compilation Support (MHS_ENABLE_COMPILATION)

When `MHS_ENABLE_COMPILATION=ON` (default):
- `psnd mhs -oMyProg file.hs` compiles to standalone executable
- Binary embeds libremidi.a (~1.3MB compressed)
- Full MHS functionality

When `MHS_ENABLE_COMPILATION=OFF`:
- `psnd mhs -oMyProg file.hs` will fail (only .c output works)
- Binary ~1.3MB smaller (no libremidi)
- REPL and -r modes work normally

### Makefile Targets

The easiest way to build different MHS variants:

| Target | Binary Size | First run | Later runs | Compilation | Description |
|--------|-------------|-----------|------------|-------------|-------------|
| `make` | ~9.8MB | ~1s | ~0.5s | Yes | Recommended. Full MHS with PKG_ZSTD + compilation |
| `make mhs-small` | ~8.5MB | ~1s | ~0.5s | No | No `-o` executable support |
| `make mhs-src` | ~9.1MB | **~9s** | ~0.5s | Yes | Source embedding |
| `make mhs-src-small` | ~7.8MB | **~9s** | ~0.5s | No | Smallest with MHS |
| `make no-mhs` | ~6.3MB | N/A | N/A | N/A | MHS disabled entirely |

### CMake Commands

For more control, use CMake directly:

```bash
# Recommended psnd build (PKG_ZSTD + compilation)
cmake ..
make

# Smaller binary without compilation support
cmake -DMHS_ENABLE_COMPILATION=OFF ..
make

# Use source embedding (smaller binary, ~9s first run)
cmake -DMHS_EMBED_MODE=SRC_ZSTD ..
make

# Smallest binary (source mode, no compilation, ~9s first run)
cmake -DMHS_EMBED_MODE=SRC_ZSTD -DMHS_ENABLE_COMPILATION=OFF ..
make

# Build standalone mhs-midi variants
cmake -DBUILD_MHS_PKG_VARIANTS=ON ..
make mhs-midi-all

# Disable MHS integration entirely
cmake -DENABLE_MHS_INTEGRATION=OFF ..
make
```

## Build Variants

### psnd Integration (Recommended)

When built with `ENABLE_MHS_INTEGRATION=ON` (default), MHS is embedded into the psnd binary using VFS with zstd compression:

- **Binary size**: ~9.8 MB (includes all MHS libraries)
- **Startup time**: ~1 second on the first run, ~0.5 seconds later
- **Self-contained**: No external dependencies required

The psnd binary uses precompiled `.pkg` files with zstd compression for optimal startup time.

### Standalone Variants

For development and testing, standalone binaries can be built:

| Variant | Binary Size | First run | Later runs | Description |
|---------|-------------|-----------|------------|-------------|
| `mhs-midi` | ~1.3 MB | ~10s | ~1s | No embedded libraries; reads them from the source tree |
| `mhs-midi-src` | ~15.5 MB | ~10s | ~0.2s | Embedded .hs source files |
| `mhs-midi-src-zstd` | ~3.5 MB | ~10s | ~0.2s | Compressed .hs sources |
| `mhs-midi-pkg` | ~15.0 MB | ~2.7s | ~0.3s | Precompiled .pkg files |
| `mhs-midi-pkg-zstd` | ~4.1 MB | ~2.5s | ~0.3s | Compressed .pkg files |

These programs keep their cache in `.mhscache` in the current directory, so the first run in each directory is slow.

**Note**: Package variants (`-pkg`, `-pkg-zstd`) require `BUILD_MHS_PKG_VARIANTS=ON`.

## Directory Structure

```
source/langs/mhs/
  CMakeLists.txt           # Build configuration
  README.md                # This file

  # psnd Integration
  dispatch.c               # CLI command registration
  register.c               # Editor language registration
  repl.c                   # REPL/run/compile entry points
  mhs_context.c/h          # State management for editor integration

  # MIDI FFI Layer
  midi_ffi.c/h             # Haskell FFI bindings for MIDI
  midi_ffi_wrappers.c      # xffi_table for FFI dispatch
  mhs_ffi_override.c       # VFS-aware file operations

  # Virtual File System
  vfs.c/h                  # VFS implementation (serves embedded content)

  # Standalone Entry Points
  mhs_midi_main.c          # Basic REPL (requires MHSDIR)
  mhs_midi_standalone_main.c  # Self-contained with VFS

  # Haskell Libraries
  lib/
    Midi.hs                # MIDI I/O
    Music.hs               # Music notation
    MusicPerform.hs        # Music playback
    MidiPerform.hs         # MIDI scheduling
    Async.hs               # Async operations
    TestMusic.hs           # Test utilities

  # Example Programs
  examples/
    HelloMidi.hs           # Basic MIDI example
    Chords.hs              # Chord progressions
    Melody.hs              # Melody generation
    Arpeggio.hs            # Arpeggios
    ListPorts.hs           # List MIDI ports
    AsyncTest.hs           # Async testing

  # Build Scripts
  scripts/
    mhs-embed.c            # C tool for embedding files
    mhs-embed.py           # Python embedding tool
    mhs-patch-eval.py      # Patch eval.c for VFS
    mhs-patch-xffi.py      # Remove xffi_table from mhs.c
    mhs-pkg.sh             # Build music.pkg

  # Tests
  tests/
    test_context.c         # Context lifecycle and null safety
    test_midi_ffi.c        # MIDI FFI unit tests
    smoke_test.cmake       # End-to-end: run Smoke.hs through the embedded runtime
    Smoke.hs               # Smoke test fixture
```

## VFS (Virtual File System)

The VFS allows embedded files to be served from memory without extracting to disk:

### Compile Definitions

| Definition | Description |
|------------|-------------|
| `VFS_USE_PKG` | Use precompiled .pkg files instead of .hs sources |
| `VFS_USE_ZSTD` | Enable zstd decompression |
| `VFS_DEBUG` | Enable debug logging |

### VFS Modes

```c
// Uncompressed .hs sources (default)
// Includes: mhs_embedded_libs.h

// Compressed .hs sources
#define VFS_USE_ZSTD
// Includes: mhs_embedded_zstd.h

// Precompiled packages
#define VFS_USE_PKG
// Includes: mhs_embedded_pkgs.h

// Compressed packages (psnd default)
#define VFS_USE_PKG
#define VFS_USE_ZSTD
// Includes: mhs_embedded_pkgs_zstd.h
```

### How VFS Works

1. `vfs_init()` initializes decompression context and dictionary
2. `mhs_fopen()` (in mhs_ffi_override.c) intercepts file opens
3. Paths starting with `/mhs-embedded` are served from embedded content
4. Other paths fall through to regular filesystem

## Compilation to Executable

When compiling Haskell to a standalone executable, the C compiler needs real files:

```bash
# Output C code only (uses VFS)
psnd mhs -oMyProg.c myfile.hs

# Compile to executable (extracts to temp dir)
psnd mhs -oMyProg myfile.hs
```

For executable output, repl.c:
1. Detects `-o<name>` where name doesn't end in `.c`
2. Extracts VFS contents to a temp directory
3. Sets MHSDIR to the temp directory
4. Adds `-optl` linker flags for MIDI libraries
5. Cleans up temp directory after compilation

### Linker Libraries

When compiling to executable, the following are linked:

**macOS:**
- `libmidi_ffi.a`, `libmusic_theory.a`, `liblibremidi.a`
- Frameworks: CoreMIDI, CoreFoundation, CoreAudio
- `-lc++` (for libremidi C++ runtime)

**Linux:**
- `libmidi_ffi.a`, `libmusic_theory.a`, `liblibremidi.a`
- `-lasound` (ALSA)
- `-lstdc++`, `-lm`

## Package System

MHS uses precompiled `.pkg` files for fast startup:

### Building Packages

```bash
# Build base.pkg (MicroHs standard library)
cd source/thirdparty/MicroHs/lib
mcabal build

# Build music.pkg (MIDI library)
mhs -Pmusic-0.1.0 -ilib Async Midi MidiPerform Music MusicPerform -o music-0.1.0.pkg
```

### Package Loading

In package mode, MHS uses:
- `-a/mhs-embedded` - Package archive search path
- `-pbase` - Preload base package
- `-pmusic` - Preload music package

## Symbol Conflicts

The MHS runtime has symbol conflicts with other psnd components:

| Original | Renamed To | Reason |
|----------|------------|--------|
| `mmalloc` | `mhs_mmalloc` | Conflicts with Csound |
| `midi_init` | `mhs_midi_init` | Conflicts with Joy MIDI |
| `xffi_table` | (removed) | Provided by midi_ffi_wrappers.c |
| `mhs_fopen` | `mhs_fopen_orig` | Overridden for VFS |
| `mhs_opendir` | `mhs_opendir_orig` | Overridden for VFS |

These renames are handled by:
- `scripts/mhs-patch-xffi.py` - Removes xffi_table
- `scripts/mhs-patch-eval.py` - Renames file operations for VFS override

## Example: Hello MIDI

```haskell
-- HelloMidi.hs
import Midi

main :: IO ()
main = do
    midiInit
    n <- midiListPorts
    putStrLn $ "Found " ++ show n ++ " MIDI ports"

    -- Open first port (or virtual port)
    if n > 0
        then midiOpenPort 0
        else midiOpenVirtual "MHS-MIDI"

    -- Play middle C
    midiNoteOn 0 60 100
    midiSleep 500
    midiNoteOff 0 60

    midiCleanup
```

Run with:
```bash
psnd mhs -r HelloMidi.hs
```

## Troubleshooting

### "Package not found: base"
Ensure `-a/mhs-embedded` is passed before `-pbase`. The archive path must be set before loading packages.

### "Module not found: Prelude"
Check that VFS is initialized and MHSDIR is set correctly. Enable `VFS_DEBUG=1` for logging.

### Compilation fails with "no such file"
For executable output, files must be extracted to temp. Check that `vfs_extract_to_temp()` succeeds.

### Slow first run (~9s)
This psnd was built with `MHS_EMBED_MODE=SRC_ZSTD` (or `SRC`), which compiles the libraries on the first run (see [Embedding Modes](#embedding-modes-mhs_embed_mode)). Rebuild with `PKG_ZSTD` to avoid it. If every run is slow, check that the cache folder is writable.

### "Compilation to executable is disabled"
This psnd was built with `MHS_ENABLE_COMPILATION=OFF` (smaller binary). Use `-o file.c` to output C code, or rebuild with `make` or `cmake -DMHS_ENABLE_COMPILATION=ON ..`.

### Source mode works but package mode fails
Source mode uses `-i` (include paths) while package mode uses `-a` (archive) and `-p` (package) flags. These are handled automatically by repl.c based on the `MHS_USE_PKG` compile definition.

## Dependencies

- **MicroHs**: `source/thirdparty/MicroHs/` - Haskell compiler/runtime
- **zstd**: `source/thirdparty/zstd-1.5.7/` - Compression (optional)
- **libremidi**: MIDI I/O library
- **Python 3**: For build scripts

## License

MHS integration follows the psnd project license. MicroHs is BSD-licensed.
