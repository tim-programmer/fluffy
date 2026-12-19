# SPDX-License-Identifier: Apache-2.0
"""Exercise the public CLI, including failure reports and the terminal."""
import csv
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from collections import Counter

fluffy = Path(sys.argv[1]).resolve()
source = Path(sys.argv[2]).resolve()
images = Path.cwd()


def run(*args, status=0):
    result = subprocess.run([fluffy, *args], capture_output=True, timeout=60)
    assert result.returncode == status, (args, result.stdout, result.stderr)
    return result.stdout


def reports():
    suite = images / "suite.toml"
    plain = run("test", suite)
    observed = run("test", suite, "--junit", "cases.xml", "--trace", "trace.csv",
                   "--profile", "profile.csv", "--coverage", "coverage.csv")
    assert plain == observed
    run("test", suite, "--junit", "same", "--trace", "./same", status=125)
    Path("input.toml").write_text('firmware="unused.elf"\n[[test]]\nname="one"')
    run("test", "input.toml", "--coverage", "input.toml", status=125)
    assert Path("input.toml").read_text().startswith("firmware")
    report = ET.parse("cases.xml").getroot()
    assert report.get("name") == "Bench & CI"
    assert report.get("failures") == "0" and len(report.findall("testcase")) == 7
    assert report.findtext("testcase/system-out") == "Ready\nOK\n"
    with open("trace.csv") as f:
        trace = Counter((r["test"], r["core"], r["pc"]) for r in csv.DictReader(f))
    with open("coverage.csv") as f:
        hits = {(r["test"], r["core"], r["pc"]): int(r["hits"]) for r in csv.DictReader(f)}
    assert hits == trace and len(hits) > 100
    with open("profile.csv") as f:
        rows = list(csv.DictReader(f))
    assert any(r["function"] == "main" for r in rows)
    assert sum(int(r["instructions"]) for r in rows) == sum(hits.values())


def failures():
    Path("cases.toml").write_text(f"""
board = '{images / "board.toml"}'
firmware = '{images / "bench_test.elf"}'
max-cycles = 50000
[[test]]
name = 'bad <"&> input'
fail-uart = "FAIL"
events = [{{at=20000, action="uart", text="n"}}]
[[test]]
name = "symbol"
fail-symbol = "main"
[[test]]
name = "no such symbol"
pass-symbol = "missing"
[[test]]
name = "cycle limit"
max-cycles = 10
[[test]]
name = "bad exit"
events = [{{at=0, action="gpio", value=7}}]
[[test]]
name = "bad core"
events = [{{at=10, action="irq", irq=1, core=1}}]
[[test]]
name = "pass condition required"
pass-uart = "not printed"
events = [{{at=20000, action="uart", text="y"}}]
[[test]]
name = "runs after failures"
exit = 42
events = [{{at=0, action="gpio", value=7}}]
""")
    run("test", "cases.toml", "--junit", "cases.xml", status=1)
    root = ET.parse("cases.xml").getroot()
    assert root.get("tests") == "8" and root.get("failures") == "7"
    assert root[0].get("name") == 'bad <"&> input'
    assert root[-1].find("failure") is None
    for case, reason in zip(root, ["fail-uart", "reached main", "missing code symbol",
                                   "cycle limit", "exit 42", "invalid interrupt",
                                   "exited before pass"]):
        assert reason in case.find("failure").get("message")
    Path("invalid.toml").write_text('[[test]]\nname="bad"\nfirmware="app"\npas-uart="ok"')
    run("test", "invalid.toml", status=125)


def bench():
    board = images / "board.toml"
    elf = images / "bench_test.elf"
    start = time.monotonic()
    run("run", "--board", board, "--hz", "100000", "--max-cycles", "10000", elf, status=124)
    assert time.monotonic() - start >= 0.09
    Path("timeout.toml").write_text(f"""
board = '{board}'
firmware = '{elf}'
[[test]]
name = "host"
timeout-ms = 10
""")
    assert b"host timeout" in run("test", "--hz", "100", "timeout.toml", status=1)
    with subprocess.Popen([fluffy, "run", "--board", board, "--terminal", "uart0",
                           "--hz", "1000000", "--timeout-ms", "5000", elf],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        line = proc.stderr.readline()
        assert b"uart0 terminal" in line, line
        with open(os.fsdecode(line.split()[-1]), "r+b", buffering=0) as port:
            data = b""
            while len(data) < 6:
                assert select.select([port], [], [], 3)[0]
                chunk = port.read(6 - len(data))
                assert chunk
                data += chunk
            assert data == b"Ready\n"
            port.write(b"y")
            out, err = proc.communicate(timeout=10)
            assert proc.returncode == 0 and out == b"Ready\nOK\n", (out, err)


def timing():
    # Synchronizing once per instruction would break the M33's paired issue.
    for case in ("timing", "dual"):
        capture = source / f"hw/captures/mcxn947-{case}.txt"
        if not capture.exists():
            continue
        Path("m33.toml").write_text(f"""
board = '{source / "hw/mcxn947/board.toml"}'
firmware = '{images / f"mcxn947_{case}.elf"}'
timeout-ms = 50000
[[test]]
name = "M33"
""")
        run("test", "m33.toml", "--profile", "counts.csv", "--junit", "m33.xml")
        assert ET.parse("m33.xml").findtext("testcase/system-out") == capture.read_text()
        with open("counts.csv") as f:
            cores = {row["core"] for row in csv.DictReader(f)}
        assert cores == ({"0", "1"} if case == "dual" else {"0"})


with tempfile.TemporaryDirectory() as temp:
    os.chdir(temp)
    reports()
    failures()
    bench()
    timing()
