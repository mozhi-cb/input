# Error reference (Input v1.0.0)

Input never aborts the interpreter: every recoverable problem is a
result map

```
{ok: false, error: "<fn>: <reason>", code: "<code>"}
```

`error` is human-readable and always starts with the function name;
`code` is stable and machine-readable. Access `.code`/`.error` only when
`.ok` is false (on failure there is no `value` key; reading `.value`
yields `null`).

## Result codes

| code | meaning | raised by |
| --- | --- | --- |
| `eof` | end of input (stdin closed or exhausted) | every reader |
| `invalid` | the line did not validate (type/format/policy) | `int`, `float`, `bool`, `required`, `read_email`, `read_range`, `confirm`, `choice`, `retry`; NUL-byte lines anywhere |
| `empty` | empty or whitespace-only input where content is required | `required` |
| `range` | integer outside `[minimum, maximum]` | `read_range` |
| `overflow` | integer too large for a 64-bit signed value | `int`, `read_range`, `retry("int")` |
| `options` | empty `options` array | `choice` |
| `args` | wrong argument type/count for the signature | all (prompt not a string, non-array options, non-integer bounds, unknown validator, attempts out of 1–10, extra arguments) |
| `terminal` | stdin is not a TTY, or the terminal cannot be switched to masked mode | `password` |
| `interrupted` | masked read interrupted by a caught signal | `password` |
| `io` | stdin read error (not EOF) | readers |

## EOF contract

- EOF is **never** converted into `""`, `0`, `false`, or a default
  value. It is always `code: "eof"`.
- Bounded loops (`confirm`, `choice`, `retry`) stop immediately on EOF —
  a closed pipe can never cause an endless retry loop.
- `read_default` returns `eof`, not the default, when stdin is closed:
  "the user pressed Enter on an empty line" and "the input stream ended"
  are different events.

## Errors that are not result maps

These come from the Mozhi runtime itself and abort the program (the
runtime evaluates no `try`/`catch` yet — it parses as a no-op in
Mozhi 3.18):

| situation | behavior |
| --- | --- |
| fewer arguments than the signature (`input.choice("x")`) | RUNTIME009 `expected at least 2 argument(s)` |
| missing export (`from Input import nope`) | PKG010 |
| package not installed / wrong case | IMPORT001 |
| corrupt, tampered, wrong-platform or wrong-ABI container | PKG012/PKG013 at install/verify/import time |

This is why the public API validates argument *types* itself and
returns `code: "args"` instead of raising: bad data from a caller is
recoverable; only structurally impossible calls abort.

## Displaying errors

```mozhi
let age = input.int("Age: ")
if !age.ok {
    echo(age.error)   # "int: expected an integer (entire input must be digits, optionally signed)"
    echo(age.code)    # "invalid"
}
```

## Security notes

- Password bytes appear only in the returned `value`; they are never
  printed, logged, or included in error messages.
- Non-TTY password reads fail closed (`terminal`) — a package must not
  claim masking it cannot provide.
- Terminal echo is restored on success, failure, EOF and
  INT/TERM/HUP/QUIT/TSTP signals.
- Input is never passed to a shell; the module performs no process
  spawning, no file I/O and no network access.
