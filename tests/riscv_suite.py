# SPDX-License-Identifier: Apache-2.0
"""Exercise suites and the terminal on RV32 boards, including failure reports."""
import csv
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from collections import Counter

fluffy = Path(sys.argv[1]).resolve()
images = Path.cwd()


def run(*args, status=0):
    result = subprocess.run([fluffy, *args], capture_output=True, timeout=60)
    assert result.returncode == status, (args, result.stdout, result.stderr)
    return result.stdout


def reports():
    suite = images / "riscv_suite.toml"
    plain = run("test", suite)
    observed = run("test", suite, "--junit", "cases.xml", "--trace", "trace.csv",
                   "--profile", "profile.csv", "--coverage", "coverage.csv")
    assert plain == observed
    report = ET.parse("cases.xml").getroot()
    assert report.get("failures") == "0" and len(report.findall("testcase")) == 7
    assert report.findtext("testcase/system-out") == "Ready\nOK\n"
    with open("trace.csv") as f:
        trace = Counter((r["test"], r["core"], r["pc"]) for r in csv.DictReader(f))
    with open("coverage.csv") as f:
        hits = {(r["test"], r["core"], r["pc"]): int(r["hits"]) for r in csv.DictReader(f)}
    assert hits == trace and len(hits) > 100
    with open("profile.csv") as f:
        rows = list(csv.DictReader(f))
    assert any(r["function"] == "trap" for r in rows)
    assert sum(int(r["instructions"]) for r in rows) == sum(hits.values())


def failures():
    Path("cases.toml").write_text(f"""
board = '{images / "riscv_board.toml"}'
firmware = '{images / "riscv_bench_test.elf"}'
max-cycles = 50000
[[test]]
name = "fail UART"
fail-uart = "FAIL"
events = [{{at=20000, action="uart", text="n"}}]
[[test]]
name = "illegal instruction"
fail-symbol = "failed"
events = [{{at=0, action="gpio", value=8}}]
[[test]]
name = "cycle limit"
events = [{{at=0, action="gpio", value=8}}]
[[test]]
name = "asleep"
events = [{{at=0, action="gpio", value=2}}]
[[test]]
name = "bad exit"
events = [{{at=0, action="gpio", value=7}}]
[[test]]
name = "no such interrupt"
events = [{{at=10, action="irq", irq=32, level=true}}]
[[test]]
name = "interrupt of a device"
events = [{{at=10, action="irq", irq=16, level=true}}]
[[test]]
name = "interrupt without a level"
events = [{{at=10, action="irq", irq=11}}]
[[test]]
name = "runs after failures"
exit = 42
events = [{{at=0, action="gpio", value=7}}]
""")
    run("test", "cases.toml", "--junit", "cases.xml", status=1)
    root = ET.parse("cases.xml").getroot()
    assert root.get("tests") == "9" and root.get("failures") == "8"
    assert root[-1].find("failure") is None
    expected = [["matched fail-uart (generic at pc 0x8"],
                ["reached failed (generic at pc 0x8", "last trap cause 2 at 0x8"],
                ["guest cycle limit (generic at pc 0x8", "last trap cause 2 at 0x8"],
                ["stopped without a result (generic at pc 0x8"],
                ["exit 42, expected 0", "last trap cause 11 at 0x8"],
                ["invalid interrupt"], ["interrupt 16 belongs to uart0"], ["irq needs level"]]
    for case, reasons in zip(root, expected):
        message = case.find("failure").get("message")
        for reason in reasons:
            assert reason in message, (reason, message)
    # Firmware for the wrong architecture, and for an extension the hart does not have.
    board = (images / "riscv_board.toml").read_text()
    Path("no-c.toml").write_text(board.replace('"m", "c"', '"m"'))
    Path("wrong.toml").write_text(f"""
board = "no-c.toml"
[[test]]
name = "compressed"
firmware = '{images / "riscv_bench_test.elf"}'
[[test]]
name = "not an ELF"
firmware = "no-c.toml"
""")
    out = run("test", "wrong.toml", status=1)
    assert b"needs the C extension" in out, out
    Path("arm.toml").write_text(f"""
[[test]]
name = "RV32 on an Arm board"
firmware = '{images / "riscv_bench_test.elf"}'
""")
    run("test", "arm.toml", status=1)


def terminal():
    # On the ESP32-C6's own UART.
    elf = images / "riscv_esp32c6_test.elf"
    run("run", "--board", images / "esp32c6.toml", "--terminal", "uart9", elf, status=125)
    Path("select.toml").write_text((images / "esp32c6.toml").read_text().replace(
        'name = "lp-sram"', 'name = "lp-sram"\nfill = 1'))
    with subprocess.Popen([fluffy, "run", "--board", "select.toml", "--terminal", "uart0",
                           "--hz", "20000000", "--timeout-ms", "10000", elf],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        line = proc.stderr.readline()
        assert b"uart0 terminal" in line, line
        with open(os.fsdecode(line.split()[-1]), "r+b", buffering=0) as port:
            def expect(text):
                data = b""
                while len(data) < len(text):
                    assert select.select([port], [], [], 5)[0], data
                    data += port.read(len(text) - len(data))
                assert data == text, data
            expect(b"Ready\n")
            port.write(b"ok")
            expect(b"OK\n")
        proc.kill()


with tempfile.TemporaryDirectory() as temp:
    os.chdir(temp)
    reports()
    failures()
    terminal()
