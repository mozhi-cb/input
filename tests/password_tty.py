#!/usr/bin/env python3
"""password_tty.py — real-PTY tests for Input.password().

Usage: password_tty.py <mz-binary> <script.mz> <workdir>

Scenario A (masking + restoration):
  * spawns `mz run tests/password_tty.mz` on a pseudo-terminal,
  * types a password at the "Pass: " prompt,
  * asserts the typed bytes never appear in the terminal output,
  * asserts the next line read IS echoed (ECHO flag was restored).

Scenario B (signal restoration):
  * spawns a fresh child, waits for the password prompt (ECHO off),
  * sends SIGINT,
  * asserts the child dies from SIGINT and the PTY slave's ECHO flag
    is set again — the terminal must never stay masked after a crash.

Exit code 0 = all scenarios passed.
"""
import os
import pty
import select
import signal
import subprocess
import sys
import termios
import time

TIMEOUT = 15.0
PASSWORD = b"topsecret"


def read_until(master, marker, timeout=TIMEOUT):
    data = b""
    deadline = time.time() + timeout
    while marker not in data and time.time() < deadline:
        r, _, _ = select.select([master], [], [], 0.1)
        if r:
            try:
                chunk = os.read(master, 4096)
            except OSError:
                break
            if not chunk:
                break
            data += chunk
    return data


def spawn(mz, script, cwd):
    master, slave = pty.openpty()
    proc = subprocess.Popen(
        [mz, "run", script],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        cwd=cwd,
        close_fds=True,
    )
    os.close(slave)
    return proc, master


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    mz, script, cwd = sys.argv[1], sys.argv[2], sys.argv[3]

    failures = []

    # --- Scenario A: masking + restore -----------------------------
    proc, master = spawn(mz, script, cwd)
    out = read_until(master, b"Pass: ")
    if b"Pass: " not in out:
        failures.append("A: password prompt never appeared")
        os.close(master)
        proc.wait()
    else:
        os.write(master, PASSWORD + b"\n")
        out += read_until(master, b"Echo: ")
        if b"PASS_LEN=%d" % len(PASSWORD) not in out:
            failures.append("A: password value not returned correctly")
        if PASSWORD in out:
            failures.append("A: SECURITY — password bytes were echoed to the terminal")
        os.write(master, b"visible\n")
        out += read_until(master, b"NEXT=visible")
        try:
            proc.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            failures.append("A: child did not exit")
            proc.kill()
        # ECHO restoration proof: the typed line must be echoed back by
        # the line discipline AND printed by the program (>= 2 hits).
        if out.count(b"visible") < 2:
            failures.append(
                "A: ECHO was not restored after password() (visible echoed %d times)"
                % out.count(b"visible")
            )
        os.close(master)

    # --- Scenario B: SIGINT during masked read ---------------------
    master, slave = pty.openpty()
    proc = subprocess.Popen(
        [mz, "run", script],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        cwd=cwd,
        close_fds=True,
    )
    out = b""
    deadline = time.time() + TIMEOUT
    while b"Pass: " not in out and time.time() < deadline:
        r, _, _ = select.select([master], [], [], 0.1)
        if r:
            try:
                chunk = os.read(master, 4096)
            except OSError:
                break
            if not chunk:
                break
            out += chunk
    if b"Pass: " not in out:
        failures.append("B: password prompt never appeared")
    else:
        proc.send_signal(signal.SIGINT)
        try:
            rc = proc.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            failures.append("B: child survived SIGINT")
            proc.kill()
            rc = None
        if rc is not None and rc != -signal.SIGINT:
            failures.append("B: expected death by SIGINT, got rc=%s" % rc)
        attrs = termios.tcgetattr(slave)
        if not (attrs[3] & termios.ECHO):
            failures.append("B: SECURITY — ECHO still disabled after SIGINT")
    os.close(master)
    os.close(slave)

    for f in failures:
        print("FAIL: " + f)
    if failures:
        return 1
    print("password_tty OK (masking, restore-after-read, restore-on-SIGINT)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
