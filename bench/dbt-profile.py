#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Name the opcode kinds in a FLUFFY_DBT_PROFILE dump read from stdin."""
from pathlib import Path
import re
import sys

CONDITIONS = "eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv".split()


def main():
    header = (Path(__file__).parent.parent / "src/core/thumb.hpp").read_text()
    body = re.search(r"enum class OpKind[^{]*\{(.*?)\};", header, re.S).group(1)
    kinds = re.findall(r"^\s*(\w+),?\s*(?://.*)?$", body, re.M)
    tables = {}
    for line in sys.stdin:
        fields = line.split()
        if not fields or fields[0] != "dbt":
            continue
        if len(fields) == 3:
            print(f"{fields[1]:20} {int(fields[2]):>12,}")
        else:
            tables.setdefault(fields[1], []).append((int(fields[3]), int(fields[2])))
    for name, rows in tables.items():
        total = sum(count for count, _ in rows)
        print(f"\n{name} (total {total:,})")
        if name != "length":
            rows.sort(reverse=True)
        for count, index in rows:
            label = (str(index) if name == "length" else
                     CONDITIONS[index] if name == "condition" else kinds[index])
            print(f"  {label:16} {count:>12,} {100 * count / total:5.1f}%")


if __name__ == "__main__":
    main()
