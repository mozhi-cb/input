# Compatibility (Input v1.0.0)

## Tested runtime

| item | value |
| --- | --- |
| Mozhi CLI | **3.18.0** (`Mozhi 3.18.0`), built from `crossberry-in/mozhi` `main` (2026-12-17) with `make -C interpreter` |
| Package manager | `mz pkg build/verify/inspect`, `mz install`, registry manager — all from that same build |
| Platform | linux-x86_64 (Debian 12, glibc, gcc 12.2) |
| Container format | MZXL v1, header ABI stamp 2, module descriptor ABI **1** |
| Module ABI | MZX ABI v1 (`sdk/include/mzx_abi.h`, frozen) |

Minimum expected: any `mz` that implements `mz pkg build --format mzx`,
binary-only installs and MZXL imports (documented from 3.14 onward;
per-platform release selection from 3.15.1; ABI-2-capable loaders from
3.16). The package is exercised end-to-end on 3.18.0 only — that is the
version the tests in `tests/` were run against.

## Artifact platform

v1.0.0 publishes a **linux-x86_64** container (`dist/Input.mzx`,
release asset `Input.mzx`). The platform triple is stamped into the
container header and checked at install *and* import time:

- linux-x86_64 → installs and imports.
- any other platform → `mz install` fails closed with PKG013
  ("built for another platform"), never a crash or silent load.

linux-aarch64 (and macOS/Windows) artifacts are a planned follow-up
milestone — they must be built *and tested* on their target platform
before being published; this release does not ship untested binaries.

## Why the module is native C (not pure .mz)

The distribution target for this package is **MZX-only**. In the Mozhi
package ecosystem that means an MZXL container whose payload is a
platform shared library — only native modules can be shipped and
installed binary-only (`mz install` rejects source for
`install = "binary-only"`). Additionally:

- `password()` needs termios control (echo off, signal-safe restore) —
  not expressible in Mozhi source;
- complete line reads need `getline()` — the runtime's built-in
  `input()` silently truncates at 1023 bytes with no overflow signal;
- TTY detection (`isatty`) for fail-closed password behavior.

All *logic* that could be written either way lives in one small,
reviewable C file (`module/input_module.c`); everything user-facing
(examples, tests, docs) is Mozhi. A pure-Mozhi variant of everything
except `password()` would be possible as a **source** package — it
cannot satisfy the MZX-only distribution requirement.

## Language-level constraints honored by this package

- **`try`/`catch` is parsed but a no-op in Mozhi 3.18** — hence the
  `{ok, error}` result-map convention (same as `mz_io`, `mz_validate`,
  `mz_convert`).
- **No ternary operator** — examples use `if`/`else`.
- **Case-sensitive package resolution** — `import input` alone does not
  find the package `Input`; use `import input from "Input"`.
- Function values cannot cross MZX ABI v1, so `retry()`'s validator is
  a type-name string, not a callback.

## Runtime requirements

- glibc Linux x86_64 with a C17 toolchain to build (`cc`), Python 3 for
  tests; no Rust, no network at build or install time.
- Importing runs module code with full process privileges (MZX
  security model: containers are checksum-verified, not sandboxed).
  Only install packages from sources you trust.

## Unsupported / out of scope in v1.0.0

- Non-linux-x86_64 artifacts.
- Callback-based `retry(prompt, validator_fn)` (needs MZX ABI v2
  callbacks; runtime supports ABI 2, deferred to a later release).
- RFC-complete email validation.
- Reading from anything other than stdin (no files, no sockets).
- Cancelling an in-progress interactive read programmatically.
