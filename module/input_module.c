/*
 * input_module.c — Input v1.0.0 MZX library module for Mozhi.
 *
 * Reliable terminal input and validation helpers, distributed as a
 * verified MZXL container (dist/Input.mzx). Implements the MZX Library
 * Module ABI v1 (sdk/include/mzx_abi.h).
 *
 * Design notes
 * ------------
 * - Every public function returns a fail-closed result map:
 *     success : {ok: true,  value: <typed value>}
 *     failure : {ok: false, error: "<fn>: <reason>", code: "<code>"}
 *   The Mozhi runtime's try/catch is not evaluated yet, so result maps
 *   are the ecosystem's recoverable-error convention (mz_io, mz_validate,
 *   mz_convert). No public function aborts the interpreter.
 * - EOF is never converted into an empty string: it is an explicit
 *   failure with code "eof".
 * - Line reads use getline(3): complete lines of any length, spaces and
 *   Unicode preserved, one trailing "\n" (or "\r\n") removed.
 * - password() masks input with termios ECHO off, restores the terminal
 *   on every path (success, error, EOF, SIGINT/SIGTERM/SIGHUP/SIGQUIT/
 *   SIGTSTP), and refuses to run when stdin is not a TTY (code
 *   "terminal") so masking is never faked.
 * - Nothing in this module logs, prints or stores password bytes.
 */
#include "mzx_abi.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <termios.h>
#include <unistd.h>

#define INPUT_VERSION "1.0.0"
#define CONFIRM_ATTEMPTS 5
#define CHOICE_ATTEMPTS 5
#define RETRY_DEFAULT_ATTEMPTS 5
#define RETRY_MAX_ATTEMPTS 10

/* ------------------------------------------------------------------ */
/* result-map constructors                                             */
/* ------------------------------------------------------------------ */

static mz_value* res_ok(mz_value* v) {
    mz_value* m = mz_value_map_new(2);
    if (!m) { mz_value_free(v); return NULL; }
    mz_value_map_set(m, "ok", mz_value_bool_new(1));
    mz_value_map_set(m, "value", v);
    return m;
}

static mz_value* res_err(const char* fn, const char* code, const char* msg) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s: %s", fn, msg);
    mz_value* m = mz_value_map_new(3);
    if (!m) return NULL;
    mz_value_map_set(m, "ok", mz_value_bool_new(0));
    mz_value_map_set(m, "error", mz_value_string_new(buf));
    mz_value_map_set(m, "code", mz_value_string_new(code));
    return m;
}

/* Deep copy of an argument value so the module owns its return tree. */
static mz_value* dup_value(const mz_value* v) {
    if (!v) return mz_value_null_new();
    switch (v->type) {
        case MZ_VALUE_NULL:   return mz_value_null_new();
        case MZ_VALUE_INT:    return mz_value_int_new(v->as.i);
        case MZ_VALUE_FLOAT:  return mz_value_float_new(v->as.f);
        case MZ_VALUE_BOOL:   return mz_value_bool_new(v->as.b);
        case MZ_VALUE_STRING: return mz_value_string_len_new(v->as.s.ptr, v->as.s.len);
        case MZ_VALUE_ARRAY: {
            mz_value* out = mz_value_array_new(v->as.a.count);
            if (!out) return NULL;
            for (size_t i = 0; i < v->as.a.count; i++) {
                mz_value* c = dup_value(v->as.a.items[i]);
                if (!c || !mz_value_array_push(out, c)) return out;
            }
            return out;
        }
        case MZ_VALUE_MAP: {
            mz_value* out = mz_value_map_new(v->as.m.count);
            if (!out) return NULL;
            for (size_t i = 0; i < v->as.m.count; i++) {
                mz_value* c = dup_value(v->as.m.values[i]);
                if (!c || !mz_value_map_set(out, v->as.m.keys[i], c)) return out;
            }
            return out;
        }
        default:
            return mz_value_null_new();
    }
}

/* ------------------------------------------------------------------ */
/* argument helpers                                                    */
/* ------------------------------------------------------------------ */

/* Optional leading prompt: argc 0 -> no prompt; argc 1 -> string or null;
 * anything else -> args failure. Returns 1 on success, 0 with *err set. */
static int opt_prompt(const mz_value* args, size_t argc, const char* fn,
                      const char** prompt, mz_value** err) {
    *prompt = NULL;
    if (argc == 0) return 1;
    if (argc >= 2) {
        *err = res_err(fn, "args", "expected at most 1 argument (prompt)");
        return 0;
    }
    const mz_value* a = args && args->type == MZ_VALUE_ARRAY && args->as.a.count
                        ? args->as.a.items[0] : NULL;
    if (!a || a->type == MZ_VALUE_NULL) return 1;
    if (a->type != MZ_VALUE_STRING) {
        *err = res_err(fn, "args", "prompt must be a string or null");
        return 0;
    }
    *prompt = a->as.s.ptr;
    return 1;
}

static const mz_value* arg_at(const mz_value* args, size_t idx) {
    if (!args || args->type != MZ_VALUE_ARRAY || idx >= args->as.a.count)
        return NULL;
    return args->as.a.items[idx];
}

/* ------------------------------------------------------------------ */
/* line reading                                                        */
/* ------------------------------------------------------------------ */

typedef enum { RL_OK, RL_EOF, RL_IO, RL_NUL } rl_status;

static void print_prompt(const char* prompt) {
    if (prompt) {
        fputs(prompt, stdout);
        fflush(stdout);
    }
}

/* Reads one complete line from stdin. Removes one trailing "\n" and a
 * preceding "\r" (CRLF). Spaces and UTF-8 bytes are preserved. */
static rl_status read_line_impl(const char* prompt, char** out) {
    *out = NULL;
    print_prompt(prompt);
    char* buf = NULL;
    size_t cap = 0;
    ssize_t n = getline(&buf, &cap, stdin);
    if (n < 0) {
        free(buf);
        if (feof(stdin)) return RL_EOF;
        if (ferror(stdin) && errno == EINTR) return RL_IO;
        return ferror(stdin) ? RL_IO : RL_EOF;
    }
    if (n > 0 && buf[n - 1] == '\n') {
        buf[--n] = '\0';
        if (n > 0 && buf[n - 1] == '\r') buf[--n] = '\0';
    }
    if (strlen(buf) != (size_t)n) {   /* embedded NUL byte */
        free(buf);
        return RL_NUL;
    }
    *out = buf;
    return RL_OK;
}

static mz_value* rl_failure(const char* fn, rl_status st) {
    switch (st) {
        case RL_EOF: return res_err(fn, "eof", "end of input");
        case RL_NUL: return res_err(fn, "invalid", "input contains a NUL byte");
        default:     return res_err(fn, "io", "stdin read error");
    }
}

/* ------------------------------------------------------------------ */
/* parsers (full-string validation, surrounding whitespace trimmed)     */
/* ------------------------------------------------------------------ */

static char* trimmed_dup(const char* s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;
    char* out = (char*)malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

typedef enum { P_OK, P_EMPTY, P_INVALID, P_OVERFLOW } p_status;

/* Signed decimal integer, entire string must match (strtoll, base 10). */
static p_status parse_i64(const char* in, long long* out) {
    char* s = trimmed_dup(in);
    if (!s) return P_INVALID;
    if (!*s) { free(s); return P_EMPTY; }
    errno = 0;
    char* end = NULL;
    long long v = strtoll(s, &end, 10);
    if (end == s || *end != '\0') { free(s); return P_INVALID; }
    if (errno == ERANGE) { free(s); return P_OVERFLOW; }
    free(s);
    *out = v;
    return P_OK;
}

/* Decimal floating point (strtod): digits, one '.', optional exponent
 * (e.g. 1.5e-3). Hex forms (0x...) are rejected. NaN/±Inf text and
 * values that overflow to a non-finite double are rejected. Extreme
 * underflow yields the returned (possibly zero) double. */
static p_status parse_f64(const char* in, double* out) {
    char* s = trimmed_dup(in);
    if (!s) return P_INVALID;
    if (!*s) { free(s); return P_EMPTY; }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { free(s); return P_INVALID; }
    errno = 0;
    char* end = NULL;
    double d = strtod(s, &end);
    if (end == s || *end != '\0') { free(s); return P_INVALID; }
    if (!isfinite(d)) { free(s); return P_INVALID; }
    free(s);
    *out = d;
    return P_OK;
}

/* Case-insensitive match against the accepted boolean words. */
static int parse_bool(const char* in, int* out) {
    char* s = trimmed_dup(in);
    if (!s || !*s) { free(s); return 0; }
    int v = -1;
    if (strcasecmp(s, "true") == 0 || strcasecmp(s, "yes") == 0 ||
        strcasecmp(s, "y") == 0) v = 1;
    else if (strcasecmp(s, "false") == 0 || strcasecmp(s, "no") == 0 ||
             strcasecmp(s, "n") == 0) v = 0;
    free(s);
    if (v < 0) return 0;
    *out = v;
    return 1;
}

/* Basic email shape (deliberately not RFC 5322): no whitespace, exactly
 * one '@', non-empty local part without leading/trailing/consecutive
 * dots, non-empty domain with at least one dot and clean dot placement,
 * alnum/'-' labels. Total length <= 254. */
static int is_local_part(const char* s, size_t n) {
    if (n == 0 || s[0] == '.' || s[n - 1] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '.') {
            if (i > 0 && s[i - 1] == '.') return 0;
            continue;
        }
        if (isalnum((unsigned char)c)) continue;
        if (strchr("!#$%&'*+/=?^_`{|}~-", c)) continue;
        return 0;
    }
    return 1;
}

static int is_domain_part(const char* s, size_t n) {
    if (n == 0 || s[0] == '.' || s[n - 1] == '.' || s[0] == '-') return 0;
    int has_dot = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '.') {
            if (s[i - 1] == '.' || s[i - 1] == '-') return 0;
            if (i + 1 < n && (s[i + 1] == '.' || s[i + 1] == '-')) return 0;
            has_dot = 1;
            continue;
        }
        if (!isalnum((unsigned char)c) && c != '-') return 0;
    }
    return has_dot;
}

static int is_basic_email(const char* s) {
    size_t len = strlen(s);
    if (len == 0 || len > 254) return 0;
    for (size_t i = 0; i < len; i++) {
        if (isspace((unsigned char)s[i])) return 0;
    }
    const char* at = strchr(s, '@');
    if (!at || strchr(at + 1, '@')) return 0;
    size_t local_n = (size_t)(at - s);
    return is_local_part(s, local_n) && is_domain_part(at + 1, len - local_n - 1);
}

/* ------------------------------------------------------------------ */
/* password(): termios masking with guaranteed restoration             */
/* ------------------------------------------------------------------ */

static struct termios g_saved_tio;
static volatile sig_atomic_t g_tio_saved = 0;
static volatile sig_atomic_t g_handlers_on = 0;
static struct sigaction g_old_sig[5];
static const int k_catch_sigs[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGTSTP };

static void restore_tio_now(void) {
    if (g_tio_saved) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved_tio);
        g_tio_saved = 0;
    }
}

static void password_sig_handler(int sig) {
    /* Restore the terminal first, then fall back to the default action
     * so Ctrl+C / kill semantics stay standard and the terminal is never
     * left with ECHO disabled. */
    restore_tio_now();
    g_handlers_on = 0;
    signal(sig, SIG_DFL);
    raise(sig);
}

static int install_protection(void) {
    if (tcgetattr(STDIN_FILENO, &g_saved_tio) != 0) return -1;
    struct termios masked = g_saved_tio;
    masked.c_lflag &= ~(ECHO);
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &masked) != 0) return -1;
    g_tio_saved = 1;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = password_sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;                 /* no SA_RESTART: interrupt reads */
    for (size_t i = 0; i < sizeof(k_catch_sigs) / sizeof(k_catch_sigs[0]); i++) {
        if (sigaction(k_catch_sigs[i], &sa, &g_old_sig[i]) != 0) {
            /* roll back the handlers installed so far, keep ECHO-off
             * until the caller restores it through restore_tio_now() */
            for (size_t j = 0; j < i; j++)
                sigaction(k_catch_sigs[j], &g_old_sig[j], NULL);
            restore_tio_now();
            return -1;
        }
    }
    g_handlers_on = 1;
    return 0;
}

static void remove_protection(void) {
    restore_tio_now();
    if (g_handlers_on) {
        g_handlers_on = 0;
        for (size_t i = 0; i < sizeof(k_catch_sigs) / sizeof(k_catch_sigs[0]); i++)
            sigaction(k_catch_sigs[i], &g_old_sig[i], NULL);
    }
}

/* ------------------------------------------------------------------ */
/* shared single-read flows                                            */
/* ------------------------------------------------------------------ */

/* read_a_line + type conversion used by int/float/bool/required/
 * read_email/read_range. Returns a result map. */
static mz_value* read_typed(const char* fn, const char* prompt,
                            int kind /* 0=str raw,1=int,2=float,3=bool,4=required,5=email */) {
    char* line = NULL;
    rl_status st = read_line_impl(prompt, &line);
    if (st != RL_OK) return rl_failure(fn, st);

    mz_value* out = NULL;
    if (kind == 0) {
        out = res_ok(mz_value_string_new(line));
    } else if (kind == 4) {
        char* t = trimmed_dup(line);
        if (t && *t) out = res_ok(mz_value_string_new(line));
        else out = res_err(fn, "empty", "input is empty or whitespace-only");
        free(t);
    } else if (kind == 1) {
        long long v;
        p_status p = parse_i64(line, &v);
        if (p == P_OK) out = res_ok(mz_value_int_new(v));
        else if (p == P_OVERFLOW)
            out = res_err(fn, "overflow", "value does not fit in a 64-bit integer");
        else if (p == P_EMPTY)
            out = res_err(fn, "invalid", "expected an integer, got empty input");
        else out = res_err(fn, "invalid", "expected an integer (entire input must be digits, optionally signed)");
    } else if (kind == 2) {
        double v;
        p_status p = parse_f64(line, &v);
        if (p == P_OK) out = res_ok(mz_value_float_new(v));
        else if (p == P_EMPTY)
            out = res_err(fn, "invalid", "expected a number, got empty input");
        else out = res_err(fn, "invalid", "expected a decimal number (NaN/Inf and hex forms are not accepted)");
    } else if (kind == 3) {
        int v;
        if (parse_bool(line, &v)) out = res_ok(mz_value_bool_new(v));
        else out = res_err(fn, "invalid", "expected one of: true, false, yes, no, y, n");
    } else { /* 5: email */
        char* t = trimmed_dup(line);
        if (t && is_basic_email(t)) out = res_ok(mz_value_string_new(t));
        else out = res_err(fn, "invalid", "expected a basic email address like user@example.com");
        free(t);
    }
    free(line);
    return out;
}

/* ------------------------------------------------------------------ */
/* exports                                                             */
/* ------------------------------------------------------------------ */

/* read([prompt]) -> string result. Complete line, spaces preserved. */
static mz_value* ex_read(const mz_value* args, size_t argc) {
    const char* prompt = NULL;
    mz_value* err = NULL;
    if (!opt_prompt(args, argc, "read", &prompt, &err)) return err;
    return read_typed("read", prompt, 0);
}

/* read_line() -> string result (never prompts). */
static mz_value* ex_read_line(const mz_value* args, size_t argc) {
    (void)args;
    if (argc != 0)
        return res_err("read_line", "args", "expected 0 arguments");
    return read_typed("read_line", NULL, 0);
}

/* int([prompt]) -> int result; single attempt, no auto-retry. */
static mz_value* ex_int(const mz_value* args, size_t argc) {
    const char* prompt = NULL;
    mz_value* err = NULL;
    if (!opt_prompt(args, argc, "int", &prompt, &err)) return err;
    return read_typed("int", prompt, 1);
}

/* float([prompt]) -> float result; single attempt. */
static mz_value* ex_float(const mz_value* args, size_t argc) {
    const char* prompt = NULL;
    mz_value* err = NULL;
    if (!opt_prompt(args, argc, "float", &prompt, &err)) return err;
    return read_typed("float", prompt, 2);
}

/* bool([prompt]) -> bool result; single attempt. */
static mz_value* ex_bool(const mz_value* args, size_t argc) {
    const char* prompt = NULL;
    mz_value* err = NULL;
    if (!opt_prompt(args, argc, "bool", &prompt, &err)) return err;
    return read_typed("bool", prompt, 3);
}

/* confirm([prompt]) -> bool result. Bounded yes/no loop. */
static mz_value* ex_confirm(const mz_value* args, size_t argc) {
    const char* prompt = NULL;
    mz_value* err = NULL;
    if (!opt_prompt(args, argc, "confirm", &prompt, &err)) return err;
    const char* p = prompt ? prompt : "Confirm? ";
    for (int attempt = 0; attempt < CONFIRM_ATTEMPTS; attempt++) {
        char* line = NULL;
        rl_status st = read_line_impl(p, &line);
        if (st != RL_OK) return rl_failure("confirm", st);
        int v;
        int ok = parse_bool(line, &v);
        free(line);
        if (ok) return res_ok(mz_value_bool_new(v));
        fputs("Please answer y or n.\n", stdout);
        fflush(stdout);
    }
    return res_err("confirm", "invalid",
                   "no valid yes/no answer after 5 attempts");
}

/* choice(prompt, options) -> selected option string result.
 * options: non-empty array of strings. Accepts a 1-based index or the
 * exact option text (case-insensitive as a fallback). Bounded retries. */
static mz_value* ex_choice(const mz_value* args, size_t argc) {
    const mz_value* prompt_v = arg_at(args, 0);
    const mz_value* opts = arg_at(args, 1);
    if (argc != 2 || !prompt_v || prompt_v->type != MZ_VALUE_STRING) {
        if (argc != 2)
            return res_err("choice", "args", "expected 2 arguments (prompt, options)");
        return res_err("choice", "args", "prompt must be a string");
    }
    if (!opts || opts->type != MZ_VALUE_ARRAY)
        return res_err("choice", "args", "options must be an array of strings");
    size_t n = opts->as.a.count;
    if (n == 0)
        return res_err("choice", "options", "options list is empty");
    for (size_t i = 0; i < n; i++) {
        const mz_value* o = opts->as.a.items[i];
        if (!o || o->type != MZ_VALUE_STRING)
            return res_err("choice", "args", "every option must be a string");
    }

    print_prompt(prompt_v->as.s.ptr);
    for (size_t i = 0; i < n; i++)
        printf("  %zu) %s\n", i + 1, opts->as.a.items[i]->as.s.ptr);

    char sel_prompt[64];
    snprintf(sel_prompt, sizeof(sel_prompt), "Select [1-%zu]: ", n);

    for (int attempt = 0; attempt < CHOICE_ATTEMPTS; attempt++) {
        char* line = NULL;
        rl_status st = read_line_impl(sel_prompt, &line);
        if (st != RL_OK) return rl_failure("choice", st);
        char* t = trimmed_dup(line);
        free(line);
        if (!t) return res_err("choice", "io", "out of memory");

        long long idx = -1;
        if (t[0] != '\0') {
            /* numeric index (1-based) — strict all-digits */
            int all_digits = 1;
            for (char* c = t; *c; c++)
                if (!isdigit((unsigned char)*c)) { all_digits = 0; break; }
            if (all_digits) parse_i64(t, &idx);
        }

        size_t hit = n; /* not found */
        if (idx >= 1 && (size_t)idx <= n) {
            hit = (size_t)idx - 1;
        } else {
            for (size_t i = 0; i < n; i++) {
                if (strcmp(t, opts->as.a.items[i]->as.s.ptr) == 0) { hit = i; break; }
            }
            if (hit == n) {
                for (size_t i = 0; i < n; i++) {
                    if (strcasecmp(t, opts->as.a.items[i]->as.s.ptr) == 0) { hit = i; break; }
                }
            }
        }
        free(t);
        if (hit < n)
            return res_ok(mz_value_string_new(opts->as.a.items[hit]->as.s.ptr));

        printf("Invalid selection — enter a number between 1 and %zu, or the option text.\n", n);
        fflush(stdout);
    }
    return res_err("choice", "invalid",
                   "no valid selection after 5 attempts");
}

/* required([prompt]) -> raw line result; rejects empty/whitespace-only. */
static mz_value* ex_required(const mz_value* args, size_t argc) {
    const char* prompt = NULL;
    mz_value* err = NULL;
    if (!opt_prompt(args, argc, "required", &prompt, &err)) return err;
    return read_typed("required", prompt, 4);
}

/* read_default(prompt, default_value) -> line or the supplied default
 * when the line is empty/whitespace-only. EOF stays EOF (never the
 * default): end of input is not the same as empty input. */
static mz_value* ex_read_default(const mz_value* args, size_t argc) {
    if (argc != 2)
        return res_err("read_default", "args", "expected 2 arguments (prompt, default_value)");
    const mz_value* prompt_v = arg_at(args, 0);
    const mz_value* def = arg_at(args, 1);
    if (!prompt_v || prompt_v->type != MZ_VALUE_STRING)
        return res_err("read_default", "args", "prompt must be a string");
    if (!def)
        return res_err("read_default", "args", "default_value must be provided");

    char* line = NULL;
    rl_status st = read_line_impl(prompt_v->as.s.ptr, &line);
    if (st != RL_OK) return rl_failure("read_default", st);
    char* t = trimmed_dup(line);
    int empty = (!t || !*t);
    free(t);
    if (empty) {
        free(line);
        return res_ok(dup_value(def));
    }
    mz_value* out = res_ok(mz_value_string_new(line));
    free(line);
    return out;
}

/* read_range(prompt, minimum, maximum) -> int result within [min, max].
 * Single attempt. */
static mz_value* ex_read_range(const mz_value* args, size_t argc) {
    if (argc != 3)
        return res_err("read_range", "args", "expected 3 arguments (prompt, minimum, maximum)");
    const mz_value* prompt_v = arg_at(args, 0);
    const mz_value* lo_v = arg_at(args, 1);
    const mz_value* hi_v = arg_at(args, 2);
    if (!prompt_v || prompt_v->type != MZ_VALUE_STRING)
        return res_err("read_range", "args", "prompt must be a string");
    if (!lo_v || lo_v->type != MZ_VALUE_INT || !hi_v || hi_v->type != MZ_VALUE_INT)
        return res_err("read_range", "args", "minimum and maximum must be integers");
    long long lo = lo_v->as.i, hi = hi_v->as.i;
    if (lo > hi)
        return res_err("read_range", "args", "minimum must be <= maximum");

    char* line = NULL;
    rl_status st = read_line_impl(prompt_v->as.s.ptr, &line);
    if (st != RL_OK) return rl_failure("read_range", st);
    long long v;
    p_status p = parse_i64(line, &v);
    free(line);
    if (p == P_OVERFLOW)
        return res_err("read_range", "overflow", "value does not fit in a 64-bit integer");
    if (p != P_OK)
        return res_err("read_range", "invalid", "expected an integer (entire input must be digits, optionally signed)");
    if (v < lo || v > hi) {
        char msg[128];
        snprintf(msg, sizeof(msg), "value %lld is outside [%lld, %lld]", v, lo, hi);
        return res_err("read_range", "range", msg);
    }
    return res_ok(mz_value_int_new(v));
}

/* password([prompt]) -> hidden input result. Fails with code "terminal"
 * when stdin is not a TTY (masking cannot be guaranteed). */
static mz_value* ex_password(const mz_value* args, size_t argc) {
    const char* prompt = NULL;
    mz_value* err = NULL;
    if (!opt_prompt(args, argc, "password", &prompt, &err)) return err;

    if (!isatty(STDIN_FILENO))
        return res_err("password", "terminal",
                       "stdin is not a terminal — refusing to read without masking");
    if (install_protection() != 0)
        return res_err("password", "terminal",
                       "cannot switch the terminal to masked mode");

    print_prompt(prompt);
    char* buf = NULL;
    size_t cap = 0;
    ssize_t n = getline(&buf, &cap, stdin);
    int interrupted = (n < 0 && ferror(stdin) && errno == EINTR);
    remove_protection();

    if (n < 0) {
        free(buf);
        if (interrupted) return res_err("password", "interrupted", "read interrupted");
        if (feof(stdin)) return res_err("password", "eof", "end of input");
        return res_err("password", "io", "stdin read error");
    }
    if (n > 0 && buf[n - 1] == '\n') {
        buf[--n] = '\0';
        if (n > 0 && buf[n - 1] == '\r') buf[--n] = '\0';
    }
    if (strlen(buf) != (size_t)n) {
        free(buf);
        fputs("\n", stdout);
        return res_err("password", "invalid", "input contains a NUL byte");
    }
    fputs("\n", stdout);   /* the typed newline was not echoed */
    fflush(stdout);
    mz_value* out = res_ok(mz_value_string_new(buf));
    free(buf);
    return out;
}

/* read_email([prompt]) -> trimmed email string result (basic check). */
static mz_value* ex_read_email(const mz_value* args, size_t argc) {
    const char* prompt = NULL;
    mz_value* err = NULL;
    if (!opt_prompt(args, argc, "read_email", &prompt, &err)) return err;
    return read_typed("read_email", prompt, 5);
}

/* retry(prompt, validator[, attempts]) -> typed result with bounded
 * re-prompting. validator is a type name — "int", "float", "bool",
 * "email" or "required". (Function values cannot cross the MZX ABI v1
 * boundary, so a Mozhi callback is not accepted in this release.)
 * attempts: 1..10, default 5. */
static mz_value* ex_retry(const mz_value* args, size_t argc) {
    if (argc < 2 || argc > 3)
        return res_err("retry", "args", "expected 2 or 3 arguments (prompt, validator[, attempts])");
    const mz_value* prompt_v = arg_at(args, 0);
    const mz_value* val_v = arg_at(args, 1);
    if (!prompt_v || prompt_v->type != MZ_VALUE_STRING)
        return res_err("retry", "args", "prompt must be a string");
    if (!val_v || val_v->type != MZ_VALUE_STRING)
        return res_err("retry", "args", "validator must be a string type name");

    int kind = -1;
    const char* expect = NULL;
    if (strcmp(val_v->as.s.ptr, "int") == 0) { kind = 1; expect = "an integer"; }
    else if (strcmp(val_v->as.s.ptr, "float") == 0) { kind = 2; expect = "a decimal number"; }
    else if (strcmp(val_v->as.s.ptr, "bool") == 0) { kind = 3; expect = "one of: true, false, yes, no, y, n"; }
    else if (strcmp(val_v->as.s.ptr, "required") == 0) { kind = 4; expect = "non-empty text"; }
    else if (strcmp(val_v->as.s.ptr, "email") == 0) { kind = 5; expect = "a basic email address like user@example.com"; }
    if (kind < 0)
        return res_err("retry", "args",
                       "validator must be one of: int, float, bool, required, email");

    int attempts = RETRY_DEFAULT_ATTEMPTS;
    if (argc == 3) {
        const mz_value* a = arg_at(args, 2);
        if (!a || a->type != MZ_VALUE_INT)
            return res_err("retry", "args", "attempts must be an integer");
        if (a->as.i < 1 || a->as.i > RETRY_MAX_ATTEMPTS)
            return res_err("retry", "args", "attempts must be between 1 and 10");
        attempts = (int)a->as.i;
    }

    for (int i = 0; i < attempts; i++) {
        char* line = NULL;
        rl_status st = read_line_impl(prompt_v->as.s.ptr, &line);
        if (st != RL_OK) return rl_failure("retry", st);

        mz_value* result = NULL;
        if (kind == 1) {
            long long v;
            p_status p = parse_i64(line, &v);
            if (p == P_OK) result = res_ok(mz_value_int_new(v));
            else if (p == P_OVERFLOW)
                result = res_err("retry", "overflow", "value does not fit in a 64-bit integer");
        } else if (kind == 2) {
            double v;
            if (parse_f64(line, &v) == P_OK) result = res_ok(mz_value_float_new(v));
        } else if (kind == 3) {
            int v;
            if (parse_bool(line, &v)) result = res_ok(mz_value_bool_new(v));
        } else if (kind == 4) {
            char* t = trimmed_dup(line);
            if (t && *t) result = res_ok(mz_value_string_new(line));
            free(t);
        } else {
            char* t = trimmed_dup(line);
            if (t && is_basic_email(t)) result = res_ok(mz_value_string_new(t));
            free(t);
        }
        free(line);
        if (result) return result;

        if (i + 1 < attempts) {
            printf("Invalid input — expected %s.\n", expect);
            fflush(stdout);
        }
    }
    char msg[128];
    snprintf(msg, sizeof(msg), "giving up after %d attempt(s)", attempts);
    return res_err("retry", "invalid", msg);
}

/* version() -> package version string (cannot fail). */
static mz_value* ex_version(const mz_value* args, size_t argc) {
    (void)args; (void)argc;
    return mz_value_string_new(INPUT_VERSION);
}

/* ------------------------------------------------------------------ */
/* module descriptor                                                   */
/* ------------------------------------------------------------------ */

static const mz_export g_exports[] = {
    { "read",         0, ex_read },
    { "read_line",    0, ex_read_line },
    { "int",          0, ex_int },
    { "float",        0, ex_float },
    { "bool",         0, ex_bool },
    { "confirm",      0, ex_confirm },
    { "choice",       2, ex_choice },
    { "required",     0, ex_required },
    { "read_default", 2, ex_read_default },
    { "read_range",   3, ex_read_range },
    { "password",     0, ex_password },
    { "read_email",   0, ex_read_email },
    { "retry",        2, ex_retry },
    { "version",      0, ex_version },
};

const mz_module_desc* mz_module_init(void) {
    static const mz_module_desc desc = {
        "Input",                 /* container identity = [package] name */
        INPUT_VERSION,
        MZX_ABI_VERSION,
        sizeof(g_exports) / sizeof(g_exports[0]),
        g_exports,
    };
    return &desc;
}
