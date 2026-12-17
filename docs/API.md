# Input API (v1.0.0)

All functions are exported by the compiled module `input` (package
`Input`). Every fallible function returns a result map:

- success → `{ok: true, value: <typed value>}`
- failure → `{ok: false, error: "<fn>: <reason>", code: "<code>"}`

`value` only exists on success; on failure `value` reads as `null`.
Codes are documented in [ERRORS.md](ERRORS.md).

Calling a function with **fewer** arguments than its signature requires
is rejected by the runtime itself (RUNTIME009, aborts the program);
wrong argument *types* and extra arguments are reported as `code: "args"`
result maps.

Import forms:

```mozhi
import input from "Input"
import Input
from Input import read
```

---

## read([prompt]) → string result

Reads one complete line from stdin. Prints `prompt` first when a string
prompt is given (pass nothing for no prompt).

- Removes one trailing newline (`\n` or `\r\n`); every other byte is
  preserved — leading/trailing spaces, tabs, Unicode.
- No length limit (getline-based): a 5000-character line comes back
  complete.
- Empty line → `{ok: true, value: ""}` (an empty line is *input*, not
  EOF).
- EOF → `{ok: false, code: "eof"}`.
- Non-string, non-null prompt or more than one argument → `code: "args"`.
- A line containing a NUL byte → `code: "invalid"`.

```mozhi
let r = input.read("Name: ")
if r.ok { echo("[" + r.value + "]") }
```

## read_line() → string result

Identical to `read()` with no prompt. Exactly 0 arguments.

## int([prompt]) → int result

Reads one line and validates it as a 64-bit signed decimal integer:

- Surrounding whitespace trimmed; optional `+`/`-`; the **entire** value
  must be digits (`42`, `-7`, `+99`, `007` OK; `12a`, `42abc`, `--5`,
  empty → `code: "invalid"`).
- Values outside the 64-bit range → `code: "overflow"` (not a guess,
  not a wrap-around).
- Single attempt: invalid input is returned to the caller — re-prompt
  yourself or use `retry()`.

```mozhi
let age = input.int("Age: ")
if age.ok { echo(age.value) } else { echo(age.error) }
```

## float([prompt]) → float result

Reads one line and validates it as a decimal floating-point number:

- Accepts `2.5`, `-0.5`, `.5`, `5.`, and exponent notation (`1.5e3` →
  `1500.0`). The value is the nearest double to the written decimal.
- Rejects: junk (`abc`, `1.5.5`), empty input, hex forms (`0x10`),
  `nan`/`inf`/`-infinity` text, and any value that would overflow to a
  non-finite double (`1e400`) — all `code: "invalid"`.
- Extreme underflow (e.g. `1e-400`) parses as `0.0` (documented
  behavior of the platform parser).
- Single attempt, like `int()`.

## bool([prompt]) → bool result

Reads one line and accepts, after trimming and case-insensitive
matching, exactly: `true`, `false`, `yes`, `no`, `y`, `n`.
Anything else (including empty input) → `code: "invalid"` — the
function never guesses. Single attempt.

## confirm([prompt]) → bool result

Interactive yes/no confirmation using the same accepted words as
`bool()`.

- Prints `prompt` (default `Confirm? ` when none is given), then re-reads
  after a wrong answer with `Please answer y or n.`
- **Bounded**: at most 5 attempts, then `code: "invalid"`.
- EOF at any point → `code: "eof"` (never an endless loop).

## choice(prompt, options) → string result

Menu selection. Prints the prompt, then a numbered list, then reads a
selection:

```
Pick a color:
  1) red
  2) green
  3) blue
Select [1-3]:
```

- `options` must be a non-empty array of strings (`code: "args"` for
  other types, `code: "options"` for `[]`).
- A selection is valid when it is a 1-based index inside the list, an
  exact match of the option text, or a case-insensitive match.
- Invalid input re-prompts with a hint, **bounded to 5 attempts**
  (`code: "invalid"`), EOF → `code: "eof"`.
- Returns the selected option **string** (iterate `options` with a
  `for` loop if you need its position).

## required([prompt]) → string result

Like `read()`, but a line that is empty or only whitespace is rejected
with `code: "empty"`. The returned value keeps the raw input (spaces
included); only the emptiness check trims.

## read_default(prompt, default_value) → string or default result

- Non-empty line → the raw line.
- Empty/whitespace-only line → a copy of `default_value` (any type:
  string, int, float, bool, array, map…).
- EOF → `code: "eof"`. End of input is **not** treated as "use the
  default"; closing stdin is a different event from pressing Enter.

## read_range(prompt, minimum, maximum) → int result

Reads one line, parses a 64-bit integer (same rules as `int()`), and
checks it against the inclusive bounds.

- `minimum`/`maximum` must be integers with `minimum <= maximum`
  (`code: "args"` otherwise — checked before any read).
- Outside the bounds → `code: "range"` with the offending value and
  bounds in the message; unparseable → `code: "invalid"`.
- Single attempt.

## password([prompt]) → string result

Reads one line with terminal echo **disabled** (termios `ECHO` off).

- Requires a real TTY on stdin. If stdin is a pipe/file → `code:
  "terminal"` *before* anything is read: masking is never faked.
- The terminal settings are restored on every exit path: success,
  read error, EOF, and SIGINT/SIGTERM/SIGHUP/SIGQUIT/SIGTSTP (the
  handler restores echo first, then chains the default action, so
  Ctrl+C still works and never leaves the terminal masked).
- After a successful read a newline is printed (the typed Enter key was
  not echoed).
- Password bytes are never printed, logged, or written anywhere by this
  package; only the result map carries the value to your program.
- EOF → `code: "eof"`; interrupted by a caught signal → `code:
  "interrupted"`.

## read_email([prompt]) → string result

Reads one line, trims it, and applies a basic structural check:

- no whitespace, exactly one `@`, non-empty local part without
  leading/trailing/consecutive dots (letters, digits and
  ``!#$%&'*+/=?^_`{|}~-`` allowed), domain with at least one dot and
  clean dot placement (letters, digits, `-`, `.`), total ≤ 254 chars.
- Success returns the **trimmed** address; failure → `code: "invalid"`.

**Limitations:** this is deliberately not RFC 5322/5325 — no quoted
strings, comments, IP-literal domains, internationalized (UTF-8) domain
names, or length-per-label checks. It catches typos, not every legal
address. For full validation use a dedicated validator alongside it.

## retry(prompt, validator[, attempts]) → typed result

Re-prompts until the line validates or attempts run out.

- `validator` is a **type name string**: `"int"`, `"float"`, `"bool"`,
  `"required"`, `"email"` (`code: "args"` otherwise). It cannot be a
  function: Mozhi function values do not cross the MZX ABI v1 boundary
  (ABI v2 callbacks are a future milestone).
- `attempts` is an optional integer 1–10 (default 5; out of range →
  `code: "args"`).
- Each failed attempt prints `Invalid input — expected <what>.` before
  retrying; success returns the same shape as the underlying reader
  (`int` → int, `required`/`email` → string, …).
- EOF → `code: "eof"`; exhausted attempts → `code: "invalid"` with
  `giving up after N attempt(s)`.

```mozhi
let n = input.retry("Age: ", "int", 3)
if n.ok { echo(n.value) }
```

## version() → string result (plain string)

Returns `"1.0.0"` — cannot fail. (It returns the plain string, not a
result map.)

---

## Import/arity notes

- Declared arities (runtime-enforced minimums): `choice` 2,
  `read_default` 2, `read_range` 3, `retry` 2, everything else 0 with
  an optional leading prompt where documented.
- Selective imports such as `from Input import int` bind the bare name
  `int` and would shadow Mozhi's built-in `int()` conversion — prefer
  the namespace/alias forms.
- The module initializes once per process; duplicate imports share the
  same instance.
