#!/usr/bin/env python3
"""Minimal test suite for os_project2 (run through `make test`).

Usage: python3 tests/run_tests.py [path/to/os_project2]

Every test runs the real binary in its own temporary directory (the program
writes output.txt into the current directory) under a hard timeout, and
compares the result with an independent reference implementation written
directly from the project statement.
Exit code is non-zero if any test fails.
"""
import bisect
import glob
import os
import random
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import traceback

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./os_project2")
TIMEOUT = 60  # seconds per run: a hang counts as a failure
DEFAULT_W = 44100


class Skip(Exception):
    pass


# --------------------------------------------------------------------------
# Independent reference implementation (straight from the specification)
# --------------------------------------------------------------------------
def ref_row(x, W):
    """Return the list of corrected windows (each a list of W floats)."""
    n = len(x)
    mask = [0] * n
    if n >= 50:
        s = sorted(x)
        lo = s[(n - 1) // 50]
        hi = s[(49 * (n - 1) + 49) // 50]
        mask = [1 if (v < lo or v > hi) else 0 for v in x]
    a, b = min(x), max(x)  # over ALL samples, outliers and tail included
    if a == b:
        y = [0.0] * n
    else:
        y = [min(1.0, max(0.0, (v - a) / (b - a))) for v in x]
    chunks = []
    for j in range(n // W):
        w = y[j * W:(j + 1) * W]
        m = mask[j * W:(j + 1) * W]
        healthy = [i for i in range(W) if m[i] == 0]
        out = []
        for i in range(W):
            if m[i] == 0:
                out.append(w[i])
                continue
            p = bisect.bisect_left(healthy, i)  # i is not healthy
            left = healthy[p - 1] if p > 0 else None
            right = healthy[p] if p < len(healthy) else None
            if left is not None and right is not None:
                out.append((w[left] + w[right]) / 2.0)
            elif left is not None:
                out.append(w[left])
            elif right is not None:
                out.append(w[right])
            else:
                out.append(0.0)
        chunks.append(out)
    return chunks


NUM6 = re.compile(r"-?\d+\.\d{6}\Z")


def compare_output(text, rows, W):
    """rows: list of token lists. Returns an error string or None."""
    if text and not text.endswith("\n"):
        return "output does not end with a newline"
    lines = text.split("\n")[:-1] if text else []
    idx = 0
    for seq, toks in enumerate(rows):
        chunks = ref_row([float(t) for t in toks], W)
        want = "ROW %d %d" % (seq, len(chunks))
        if idx >= len(lines) or lines[idx] != want:
            got = lines[idx] if idx < len(lines) else "<end of file>"
            return "expected %r, got %r" % (want, got[:80])
        idx += 1
        for j, ref in enumerate(chunks):
            if idx >= len(lines):
                return "missing CHUNK %d of row %d" % (j, seq)
            parts = lines[idx].split(" ")
            if parts[0] != "CHUNK" or len(parts) < 2 or parts[1] != str(j):
                return "row %d: expected CHUNK %d, got %r" % (seq, j, lines[idx][:40])
            vals = parts[2:]
            if len(vals) != W:
                return "row %d chunk %d: %d values, expected %d" % (seq, j, len(vals), W)
            for i, (v, r) in enumerate(zip(vals, ref)):
                if not NUM6.match(v):
                    return "row %d chunk %d value %d: bad format %r" % (seq, j, i, v)
                if abs(float(v) - r) > 1e-6:
                    return "row %d chunk %d value %d: got %s, expected %.6f" % (seq, j, i, v, r)
            idx += 1
    if idx != len(lines):
        return "extra records after the last expected one: %r" % lines[idx][:40]
    return None


# --------------------------------------------------------------------------
# Harness helpers
# --------------------------------------------------------------------------
class Workdir:
    def __enter__(self):
        self.path = tempfile.mkdtemp(prefix="osp2_")
        return self.path

    def __exit__(self, *a):
        shutil.rmtree(self.path, ignore_errors=True)


def run(args, cwd, prefix=()):
    """Run the binary; returns (rc, stdout, stderr). Fails on timeout."""
    p = subprocess.Popen(list(prefix) + [BIN] + list(args), cwd=cwd,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         text=True, start_new_session=True)
    try:
        out, err = p.communicate(timeout=TIMEOUT)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        p.communicate()
        raise AssertionError("timeout after %ds (hang/deadlock?)" % TIMEOUT)
    return p.returncode, out, err


def write(path, text):
    with open(path, "w") as f:
        f.write(text)


def rows_to_text(rows):
    return "".join(" ".join(r) + "\n" for r in rows)


def no_tmp_left(ws):
    left = glob.glob(os.path.join(ws, "output.txt.tmp.*"))
    assert not left, "temporary file left behind: %s" % left


def e2e(rows, W=None, C=None, text=None):
    """Run on `rows` (or raw `text`), expect success, compare with reference."""
    with Workdir() as ws:
        write(os.path.join(ws, "input.txt"), text if text is not None else rows_to_text(rows))
        args = ["input.txt"] + ([str(W)] if W else []) + ([str(C)] if C else [])
        rc, _, err = run(args, ws)
        assert rc == 0, "exit code %d, stderr: %s" % (rc, err.strip()[:200])
        out = open(os.path.join(ws, "output.txt")).read()
        no_tmp_left(ws)
        bad = compare_output(out, rows, W or DEFAULT_W)
        assert bad is None, bad
        return out


def expect_failure(args_or_text, W=None, preexisting=None, raw_args=None):
    """Run something that must fail. Returns stderr."""
    with Workdir() as ws:
        if preexisting is not None:
            write(os.path.join(ws, "output.txt"), preexisting)
        if raw_args is not None:
            args = raw_args
        else:
            write(os.path.join(ws, "input.txt"), args_or_text)
            args = ["input.txt"] + ([str(W)] if W else [])
        rc, _, err = run(args, ws)
        assert rc != 0, "expected non-zero exit, got 0"
        no_tmp_left(ws)
        out = os.path.join(ws, "output.txt")
        if preexisting is None:
            assert not os.path.exists(out), "output.txt must not exist after a failure"
        else:
            assert open(out).read() == preexisting, "old output.txt was modified"
        return err


rng = random.Random(20260101)


def rand_row(n, ints=False, lo=-50.0, hi=50.0):
    if ints:
        return [str(rng.randint(0, 9)) for _ in range(n)]  # many ties
    return [repr(round(rng.uniform(lo, hi), 3)) for _ in range(n)]


TESTS = []


def test(f):
    TESTS.append(f)
    return f


# --------------------------------------------------------------------------
# 1. valid / invalid input
# --------------------------------------------------------------------------
@test
def t1_handout_example_and_blank_lines():
    text = "1 2 3\n\n  \t \n5 5 5 5 5 5 5 5\n"
    with Workdir() as ws:
        write(os.path.join(ws, "input.txt"), text)
        rc, _, err = run(["input.txt", "4", "2"], ws)
        assert rc == 0, err
        got = open(os.path.join(ws, "output.txt")).read()
    want = ("ROW 0 0\nROW 1 2\n"
            "CHUNK 0 0.000000 0.000000 0.000000 0.000000\n"
            "CHUNK 1 0.000000 0.000000 0.000000 0.000000\n")
    assert got == want, "output differs from the handout example:\n" + got


@test
def t1_empty_and_blank_only_files():
    for text in ("", "\n\n   \n\t\n"):
        out = e2e([], W=4, text=text)
        assert out == "", "empty input must give an empty output.txt"


@test
def t1_number_formats_and_separators():
    row = ["-0.5", "1.2e-3", ".5", "5.", "+3", "1E2", "0", "-0", "1e100", "-1e100"]
    text = "  -0.5\t1.2e-3   .5 5. +3\t\t1E2 0 -0 1e100 -1e100 \n7 8 9 1"  # no final \n
    e2e([row, ["7", "8", "9", "1"]], W=2, text=text)


@test
def t1_invalid_tokens_report_physical_line():
    bad_tokens = ["NaN", "Infinity", "inf", "abc12", "x10", "1e", "1e+", ".", "+", "--1",
                  "1..2", "0x10", "1,5", "1e101", "-1e101", "1e999", "1e-400"]
    for bad in bad_tokens:
        # physical line 3 (line 2 is blank and takes no sequence number)
        err = expect_failure("1 2 3\n\n7 %s 9\n" % bad, W=2)
        assert "line 3" in err, "token %r: error does not name physical line 3: %r" % (bad, err[:120])


@test
def t1_too_many_samples():
    err = expect_failure(" ".join(["1"] * 100001) + "\n", W=100)
    assert "line 1" in err, err[:120]


@test
def t1_bad_arguments():
    ok_file = "1 2 3 4\n"
    cases = [[], ["input.txt", "10", "2", "3"], ["input.txt", "1"], ["input.txt", "0"],
             ["input.txt", "44101"], ["input.txt", "abc"], ["input.txt", "1.5"],
             ["input.txt", "-3"], ["input.txt", "+5"], ["input.txt", "10", "0"],
             ["input.txt", "10", "5"], ["input.txt", "10", "x"], [""]]
    for args in cases:
        with Workdir() as ws:
            write(os.path.join(ws, "input.txt"), ok_file)
            rc, _, _ = run(args, ws)
            assert rc != 0, "arguments %r should be rejected" % (args,)
            assert not os.path.exists(os.path.join(ws, "output.txt")), "output.txt created for %r" % (args,)


@test
def t1_missing_input_file():
    expect_failure(None, raw_args=["does_not_exist.txt", "10", "2"])


# --------------------------------------------------------------------------
# 2. outlier detection (thresholds, ties, lengths 1/49/50/51/100)
# --------------------------------------------------------------------------
@test
def t2_outlier_lengths_vs_reference():
    for n in (1, 49, 50, 51, 100, 101, 150, 200):
        for W in (2, 5):
            e2e([rand_row(n), rand_row(n, ints=True)], W=W)  # distinct values and many ties


@test
def t2_outlier_threshold_examples():
    # 0..99: only 0 and 99 are outliers -> replaced by their only healthy neighbour
    out = e2e([[str(i) for i in range(100)]], W=100)
    first = out.split("\n")[1].split(" ")
    assert first[2] == "0.010101" and first[-1] == "0.989899", "0..99: wrong outlier handling"
    # 0..49: formula flags nothing, so values stay i/49
    out = e2e([[str(i) for i in range(50)]], W=50)
    first = out.split("\n")[1].split(" ")
    assert first[2] == "0.000000" and first[-1] == "1.000000", "0..49 must have no outliers"


# --------------------------------------------------------------------------
# 3. normalisation
# --------------------------------------------------------------------------
@test
def t3_normalisation():
    e2e([["3.5"] * 60], W=10)                      # constant array -> zeros
    e2e([rand_row(40, lo=-100, hi=100)], W=8)      # negative and positive values
    # global max sits in the incomplete tail (indices 50..56) and must still count
    row = [str(i) for i in range(1, 57)] + ["1000"]
    out = e2e([row], W=10)
    assert "1.000000" not in out, "tail sample was ignored by Min-Max"
    # a huge outlier inside a full window shrinks everything else
    e2e([[str(i) for i in range(1, 100)] + ["100000"]], W=20)


# --------------------------------------------------------------------------
# 4. window boundaries
# --------------------------------------------------------------------------
@test
def t4_window_boundaries():
    e2e([rand_row(n) for n in (1, 4, 5, 6, 9, 10, 11)], W=5, C=3)
    e2e([rand_row(n) for n in (59, 60, 61, 119, 120)], W=60, C=2)


# --------------------------------------------------------------------------
# 5. outlier correction inside one window
# --------------------------------------------------------------------------
def crafted_150():
    vals = [round(rng.uniform(10, 20), 4) for _ in range(150)]
    vals[12], vals[13] = 0.0, 1.0        # two lowest  -> outliers
    vals[140], vals[141] = 100.0, 101.0  # two highest -> outliers
    return [repr(v) for v in vals]


@test
def t5_correction_cases():
    row = crafted_150()
    # W=2: windows 6 and 70 contain only outliers -> no healthy sample -> zeros
    out = e2e([row], W=2).split("\n")
    assert out[1 + 6] == "CHUNK 6 0.000000 0.000000", "window without healthy samples must be 0"
    assert out[1 + 70] == "CHUNK 70 0.000000 0.000000"
    # W=10: consecutive outliers 12,13 use healthy 11 and 14; outliers 140,141 sit at the
    # start of their window and must use only the right side (never sample 139).
    e2e([row], W=10)
    e2e([row], W=3)
    e2e([row], W=150)


# --------------------------------------------------------------------------
# 6. workers: one per window, cap C, real concurrency, order preserved
# --------------------------------------------------------------------------
@test
def t6_order_preserved_for_all_caps():
    rows = [rand_row(100), rand_row(7), rand_row(100, ints=True)]
    for C in (1, 2, 3, 4):
        e2e(rows, W=2, C=C)  # 50 windows per big row, many more than C


@test
def t6_worker_count_cap_and_concurrency_with_strace():
    if not shutil.which("strace"):
        raise Skip("strace not installed (sudo apt install strace)")
    create = re.compile(r"^(\d+)\s+(?:clone3?|fork|vfork)\(.*\)\s*=\s*(\d+)\s*$")
    create_r = re.compile(r"^(\d+)\s+<\.\.\.\s+(?:clone3?|fork|vfork)\s+resumed>.*=\s*(\d+)\s*$")
    wait = re.compile(r"^(\d+)\s+wait4\(.*\)\s*=\s*(\d+)\s*$")
    wait_r = re.compile(r"^(\d+)\s+<\.\.\.\s+wait4\s+resumed>.*=\s*(\d+)\s*$")
    rows = [rand_row(25), rand_row(9), rand_row(40)]  # W=10 -> 2, 0 and 4 windows
    expected_workers = 6
    for C in (1, 2, 4):
        with Workdir() as ws:
            write(os.path.join(ws, "input.txt"), rows_to_text(rows))
            log = os.path.join(ws, "trace.log")
            rc, _, err = run(["input.txt", "10", str(C)], ws,
                             prefix=["strace", "-f", "-qq", "-o", log,
                                     "-e", "trace=clone,clone3,fork,vfork,wait4"])
            if rc != 0 and "ptrace" in err.lower():
                raise Skip("strace/ptrace not permitted here")
            assert rc == 0, err[:200]
            outstanding, peak, workers, root = {}, {}, 0, None
            for line in open(log):
                m = create.match(line) or create_r.match(line)
                if m:
                    parent, child = int(m.group(1)), int(m.group(2))
                    root = root or parent  # main is the first process that forks
                    outstanding.setdefault(parent, set()).add(child)
                    if parent != root:
                        workers += 1
                        peak[parent] = max(peak.get(parent, 0), len(outstanding[parent]))
                    continue
                m = wait.match(line) or wait_r.match(line)
                if m:
                    parent, reaped = int(m.group(1)), int(m.group(2))
                    outstanding.get(parent, set()).discard(reaped)
            assert workers == expected_workers, "C=%d: %d workers forked, expected %d" % (C, workers, expected_workers)
            top = max(peak.values())
            assert top <= C, "C=%d: %d workers alive at once (cap exceeded)" % (C, top)
            if C > 1:
                assert top >= 2, "C=%d: workers never ran concurrently" % C
            else:
                assert top == 1


# --------------------------------------------------------------------------
# 7. 100000-sample transfers (larger than the pipe capacity)
# --------------------------------------------------------------------------
@test
def t7_large_arrays():
    big = rand_row(100000, lo=-1000, hi=1000)
    e2e([big], W=DEFAULT_W, C=4)                                     # default W: 2 windows of 44100 doubles
    e2e([big, rand_row(1), rand_row(60000)], W=10000, C=2)


# --------------------------------------------------------------------------
# 8. failures and safe output
# --------------------------------------------------------------------------
@test
def t8_failure_keeps_old_output_and_leaves_no_tmp():
    old = "OLD CONTENT\n"
    # bad token on a LATER row: earlier rows were already processed, nothing may be published
    good = rows_to_text([rand_row(30), rand_row(30)])
    expect_failure(good + "1 2 oops 4\n", W=5, preexisting=old)
    expect_failure("", raw_args=["missing.txt", "5"], preexisting=old)
    expect_failure(" ".join(["1"] * 100001) + "\n", W=50, preexisting=old)


@test
def t8_success_replaces_old_output_and_no_processes_left():
    with Workdir() as ws:
        write(os.path.join(ws, "output.txt"), "OLD CONTENT\n")
        rows = [rand_row(30)]
        write(os.path.join(ws, "input.txt"), rows_to_text(rows))
        rc, _, err = run(["input.txt", "5", "2"], ws)
        assert rc == 0, err
        assert compare_output(open(os.path.join(ws, "output.txt")).read(), rows, 5) is None
        no_tmp_left(ws)
    if shutil.which("pgrep"):
        r = subprocess.run(["pgrep", "-x", os.path.basename(BIN)], capture_output=True, text=True)
        assert r.stdout.strip() == "", "stray %s processes after exit: %s" % (os.path.basename(BIN), r.stdout.split())


# --------------------------------------------------------------------------
def main():
    if not os.access(BIN, os.X_OK):
        print("error: %s not found or not executable (run `make` first)" % BIN)
        return 2
    failed = skipped = 0
    for f in TESTS:
        try:
            f()
            print("PASS  %s" % f.__name__)
        except Skip as s:
            skipped += 1
            print("SKIP  %s  (%s)" % (f.__name__, s))
        except Exception as e:  # AssertionError or unexpected crash
            failed += 1
            print("FAIL  %s: %s" % (f.__name__, e))
            if not isinstance(e, AssertionError):
                traceback.print_exc()
    print("\n%d tests, %d failed, %d skipped" % (len(TESTS), failed, skipped))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
