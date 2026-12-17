#!/usr/bin/env bash
# run_tests.sh — full verification pipeline for the Input package.
#
#   1. build the MZX container        (mz pkg build --format mzx)
#   2. verify + inspect it            (no code execution)
#   3. structural container checks    (tests/container_check.py)
#   4. tamper rejection               (flipped byte must fail verify)
#   5. binary-only install into a sandbox app dir
#   6. scenario tests over piped stdin (tests/*.mz + fixtures)
#   7. real-PTY password tests        (tests/password_tty.py)
#   8. examples over piped stdin
#
# Usage: MZ=/path/to/mz bash tests/run_tests.sh
#        bash tests/run_tests.sh /path/to/mz
# Exit 0 = everything passed.
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
MZ="${1:-${MZ:-}}"
if [ -z "$MZ" ]; then
    if command -v mz >/dev/null 2>&1; then MZ="$(command -v mz)";
    elif [ -x "$REPO/../mozhi-src/interpreter/build/mozhi" ]; then
        MZ="$REPO/../mozhi-src/interpreter/build/mozhi";
    else
        echo "run_tests: no mz binary found (set MZ=/path/to/mz)" >&2
        exit 2
    fi
fi
MZ="$(cd "$(dirname "$MZ")" && pwd)/$(basename "$MZ")"

PASS=0
FAIL=0
ok()   { PASS=$((PASS+1)); echo "  ok   $1"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL $1"; }

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
APP="$WORK/app"
mkdir -p "$APP"

echo "== 1. build (mz pkg build --format mzx)"
cd "$REPO" || exit 2
if "$MZ" pkg build --format mzx . >"$WORK/build.log" 2>&1; then
    ok "container written"
else
    bad "pkg build"; sed 's/^/       /' "$WORK/build.log"; exit 1
fi
[ -f "$REPO/build/Input.mzx" ] && ok "build/Input.mzx exists" || bad "build/Input.mzx missing"

echo "== 2. verify + inspect"
if "$MZ" pkg verify "$REPO/build/Input.mzx" >"$WORK/verify.log" 2>&1; then
    ok "pkg verify"
else
    bad "pkg verify"; sed 's/^/       /' "$WORK/verify.log"
fi
grep -q "module:    input" "$WORK/verify.log" && ok "module name" || bad "module name"
grep -q "14 declared" "$WORK/verify.log" && ok "14 exports declared" || bad "export count"
grep -q "module code was not executed" "$WORK/verify.log" \
    && ok "verify does not execute code" || bad "verify execution note"
"$MZ" pkg inspect "$REPO/build/Input.mzx" >"$WORK/inspect.log" 2>&1
grep -q "read(0)" "$WORK/inspect.log" && ok "inspect lists read(0)" || bad "inspect read(0)"
grep -q "choice(2)" "$WORK/inspect.log" && ok "inspect lists choice(2)" || bad "inspect choice(2)"

echo "== 3. structural container checks"
if python3 "$SCRIPT_DIR/container_check.py" "$REPO/build/Input.mzx" "$REPO/mozhi.toml"; then
    ok "container_check"
else
    bad "container_check"
fi

echo "== 4. tamper rejection (payload bit-flip must fail verify)"
python3 - "$REPO/build/Input.mzx" "$WORK/tampered.mzx" <<'PY'
import sys
data = bytearray(open(sys.argv[1], "rb").read())
data[-100] ^= 0x01
open(sys.argv[2], "wb").write(bytes(data))
PY
if "$MZ" pkg verify "$WORK/tampered.mzx" >/dev/null 2>&1; then
    bad "tampered container passed verify"
else
    ok "tampered container rejected"
fi

echo "== 5. binary-only install (source excluded)"
cp -r "$REPO" "$WORK/repo"
rm -rf "$WORK/repo/build" "$WORK/repo/.git"
(
    cd "$WORK/repo" || exit 1
    "$MZ" pkg build --format mzx . >/dev/null 2>&1
) || { bad "rebuild in sandbox repo"; exit 1; }
if (cd "$APP" && "$MZ" i "$WORK/repo" >"$WORK/install.log" 2>&1); then
    ok "mz install"
else
    bad "mz install"; sed 's/^/       /' "$WORK/install.log"
fi
INST="$APP/.pkg/Input"
if [ -d "$INST" ]; then
    LAYOUT="$(ls -A "$INST" | sort | tr '\n' ' ' | sed 's/ $//')"
    if [ "$LAYOUT" = "Input.mzx metadata.json mozhi.toml" ]; then
        ok "installed layout is exactly 3 files ($LAYOUT)"
    else
        bad "installed layout: $LAYOUT"
    fi
    if [ -e "$INST/module" ] || [ -e "$INST/sdk" ] || [ -e "$INST/tests" ]; then
        bad "source leaked into binary-only install"
    else
        ok "no source in install"
    fi
else
    bad "installed package dir missing"
fi

echo "== 6. scenario tests (piped stdin)"
cd "$APP" || exit 2
for t in basic integer float boolean validation choice errors; do
    OUT="$(cat "$SCRIPT_DIR/fixtures/$t.in" | "$MZ" run "$SCRIPT_DIR/$t.mz" 2>"$WORK/$t.err")"
    RC=$?
    if [ $RC -eq 0 ] && printf '%s\n' "$OUT" | grep -qF "$t OK"; then
        ok "$t.mz"
    else
        bad "$t.mz (rc=$RC)"
        sed 's/^/       /' "$WORK/$t.err" | head -12
    fi
    # UI assertions that live outside the program's own view
    case "$t" in
        choice)
            printf '%s\n' "$OUT" | grep -q "  1) red" && ok "choice menu printed" || bad "choice menu printed"
            printf '%s\n' "$OUT" | grep -q "Invalid selection" && ok "choice retry hint" || bad "choice retry hint"
            printf '%s\n' "$OUT" | grep -q "Please answer y or n." && ok "confirm retry hint" || bad "confirm retry hint"
            ;;
        basic)
            printf '%s\n' "$OUT" | grep -q "^Name: " && ok "prompt printed" || bad "prompt printed"
            ;;
    esac
done

echo "== 7. password over a real PTY"
if python3 "$SCRIPT_DIR/password_tty.py" "$MZ" "$SCRIPT_DIR/password_tty.mz" "$APP"; then
    ok "password_tty"
else
    bad "password_tty"
fi

echo "== 8. examples"
run_example() {
    local name="$1" fixture="$2"; shift 2
    local rc
    out="$(cat "$SCRIPT_DIR/fixtures/$fixture" | "$MZ" run "$REPO/examples/$name.mz" 2>"$WORK/ex_$name.err")"
    rc=$?
    if [ $rc -ne 0 ]; then
        bad "examples/$name.mz (rc=$rc)"
        sed 's/^/       /' "$WORK/ex_$name.err" | head -10
        return
    fi
    local pat all_ok=1
    for pat in "$@"; do
        printf '%s\n' "$out" | grep -qF "$pat" || { all_ok=0; bad "examples/$name.mz missing output: $pat"; }
    done
    [ $all_ok -eq 1 ] && ok "examples/$name.mz"
}
run_example basic        example_basic.in        "Hello Ada, age 36"
run_example calculator   example_calculator.in   "mul"
run_example registration example_registration.in "registered: Grace <grace@example.com> age 30"
run_example interactive_menu example_menu.in     "hello, world!" "goodbye"

echo
echo "run_tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
