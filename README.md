# Input

Reliable terminal input and validation helpers for Mozhi: complete line
reads, typed integer/float/bool parsing, bounded confirm/choice menus,
defaults, ranges, basic email checks and masked password entry — as a
verified, MZX-only binary package.

```mozhi
import input from "Input"

let name = input.read("Name: ")
let age = input.int("Age: ")

if name.ok and age.ok {
    if input.confirm("Continue? ").value {
        echo("Welcome " + name.value + " (" + string(age.value) + ")")
    }
}
```

Every function returns a fail-closed **result map** — nothing in this
package aborts the interpreter:

| shape | meaning |
| --- | --- |
| `{ok: true, value: <v>}` | success, typed value in `value` |
| `{ok: false, error: "fn: reason", code: "…"}` | failure, machine-readable `code` |

End-of-input is **never** silently converted into an empty string: it is
an explicit failure with `code == "eof"`.

## Install

```sh
mz i github:mozhi-cb/Input@v1.0.0     # release artifact (binary-only)
mz i github:mozhi-cb/Input            # latest release
```

From a checkout (builds the container first):

```sh
mz pkg build --format mzx .
mz i .
```

The installed package contains exactly three files — `mozhi.toml`,
`Input.mzx`, `metadata.json`. No source code is installed
(`install = "binary-only"`, `exclude_source = true`).

## Import

Package name is `Input`. All three forms work:

```mozhi
import input from "Input"   # recommended: lowercase handle, full API
import Input                # namespace import under its own name
from Input import read      # selective import of single functions
```

> Note: `import input` (lowercase, no alias) does **not** resolve —
> package directory lookup is case-sensitive in Mozhi 3.18. Use the
> alias form above.

## Quick start

```mozhi
import input from "Input"

let name = input.read("Enter your name: ")       # complete line, any length
let age  = input.int("Enter your age: ")         # 42 / -7 / +99, junk rejected
let price = input.float("Enter price: ")         # 2.5, 1.5e3 accepted
let on    = input.bool("Enable feature? ")       # true/yes/y, false/no/n

if name.ok and age.ok and price.ok and on.ok {
    echo(name.value + " is " + string(age.value))
}

let go = input.confirm("Continue? ")             # bounded y/n, never loops forever
if go.ok and go.value { echo("ok") }
```

More examples in [`examples/`](examples/): `basic.mz`,
`calculator.mz`, `registration.mz`, `interactive_menu.mz`.

## API summary

| function | returns `value` | notes |
| --- | --- | --- |
| `read([prompt])` | string | complete line, spaces/UTF-8 preserved, no length cap |
| `read_line()` | string | same, never prompts |
| `int([prompt])` | int (64-bit) | full-string parse; `overflow` code on >64-bit |
| `float([prompt])` | float | decimals + exponent; NaN/Inf/hex rejected |
| `bool([prompt])` | bool | `true/false/yes/no/y/n`, case-insensitive |
| `confirm([prompt])` | bool | bounded (5 attempts), then `invalid` |
| `choice(prompt, options)` | string | 1-based index or option text; bounded (5) |
| `required([prompt])` | string | rejects empty/whitespace-only (`empty`) |
| `read_default(prompt, default)` | string or default | empty line → default; EOF stays `eof` |
| `read_range(prompt, min, max)` | int | inclusive bounds, `range` code outside |
| `password([prompt])` | string | **masked** (termios), TTY only, always restored |
| `read_email([prompt])` | string | basic shape check (not RFC 5322) |
| `retry(prompt, validator[, attempts])` | typed | bounded re-prompt: `int float bool required email` |
| `version()` | string | `"1.0.0"` |

Full signatures, behavior and examples: [docs/API.md](docs/API.md).
Failure codes: [docs/ERRORS.md](docs/ERRORS.md).
Supported platforms/versions: [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md).

## Passwords

`password()` turns off terminal echo with `termios`, reads one line, and
restores the terminal on **every** path — success, error, EOF, and
SIGINT/SIGTERM/SIGHUP/SIGQUIT/SIGTSTP (restore happens before the
signal's default action). When stdin is not a TTY it fails with
`code == "terminal"` instead of pretending to mask. Password bytes are
never printed, logged or stored by this package.

## Build from source

Requirements: a C17 compiler, Python 3, and the Mozhi CLI (`mz`,
3.14+; tested on 3.18.0).

```sh
mz pkg build --format mzx .     # compiles module/*.c, wraps build/Input.mzx
mz pkg verify build/Input.mzx   # container + checksums, no code execution
bash tests/run_tests.sh         # build, verify, install, 7 suites, PTY, examples
```

The vendored ABI header (`sdk/include/mzx_abi.h`) is the published MZX
Library Module ABI v1 contract; the module is ordinary C compiled by the
`[build]` section of `mozhi.toml`.

## Platform support

v1.0.0 ships a **linux-x86_64** artifact (see COMPATIBILITY.md). The
container is platform-stamped, so `mz install` on another platform fails
closed with PKG013 instead of loading a foreign binary.

## License

MIT — see [LICENSE](LICENSE).
