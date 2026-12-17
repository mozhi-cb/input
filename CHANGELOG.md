# Changelog

## 1.0.0 — 2026-12-17

First stable release. MZX-only distribution (`dist/Input.mzx`, MZXL v1,
ABI 1, linux-x86_64).

- Readers: `read`, `read_line`, `required`, `read_default`,
  `read_range`, `read_email` — complete lines (no length cap), spaces
  and UTF-8 preserved, explicit `eof` code, never a silent empty string.
- Typed parsing: `int` (full-string, 64-bit, `overflow` code), `float`
  (decimals + exponents, NaN/Inf/hex rejected), `bool`
  (`true/false/yes/no/y/n`, case-insensitive, unknown rejected).
- Interaction: `confirm` and `choice` with bounded retries (5) and
  EOF-safe exits; `retry` with type-name validators (bounded, 1–10
  attempts).
- `password`: termios masking, TTY-only (fail-closed `terminal` code),
  terminal restored on success, error, EOF and INT/TERM/HUP/QUIT/TSTP.
- Fail-closed result maps everywhere (`{ok, value}` / `{ok, error,
  code}`); no public function aborts the interpreter.
- `version()` → `"1.0.0"`.
- Tests: 7 piped-stdin scenario suites, real-PTY password tests
  (masking, echo restoration, SIGINT restoration), structural container
  checks, tamper rejection, binary-only install layout checks, 4 runnable
  examples — 29 checks via `tests/run_tests.sh`.
