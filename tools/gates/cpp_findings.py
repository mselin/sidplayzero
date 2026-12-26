#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The C++ findings of the gates, one to a line: "path:line: what is wrong".

  tools/gates/cpp_findings.py complexity LIMIT PATH...   functions over the limit, measured by lizard
  tools/gates/cpp_findings.py dead PATH...               functions that nothing calls, found by cppcheck

tools/gates/introduced compares these lines at a change with the lines at its base, so a line says only what
the gate judges. lizard's own warnings also give a function's length: with them, a comment added to an old
function that is over the limit would count as a new finding. The complexity comes last, as "(23 > 20)",
in the form ruff uses, and `introduced` lets it go down.

cppcheck reads every path given, so that a call from a test counts, and only what it finds in the first path
is printed. It reads without the build's settings: a file it cannot make sense of loses its calls, and the
function it called may then be reported. It knows nothing of the callers in a library, and takes a virtual
function that overrides another for used.

Ends with 0 when the analyzer worked, whatever it found, and with 2 or 3 when it did not.
"""

import csv
import re
import shutil
import subprocess
import sys

GENERATED = "src/ui/fonts/*"     # tools/make_fonts.py writes them
DEAD = re.compile(r"[^:]+:\d+: \[unusedFunction\]")


def output_of(command):
    """What the analyzer printed. Ends the program if it is missing or failed."""
    if shutil.which(command[0]) is None:
        print(f"{command[0]} not found. Install it, or the gate cannot judge this change.")
        sys.exit(3)
    process = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, errors="replace")
    if process.returncode != 0:
        print(f"{command[0]} ended with status {process.returncode}\n{process.stdout[-2000:]}")
        sys.exit(2)
    return process.stdout


def complexity(limit, paths):
    # -i -1: a warning is no failure. The columns: lines of code, complexity, tokens, parameters, length,
    # a summary, the file, the name, the name with its parameters, the first line, the last line.
    listing = output_of(["lizard", "-l", "cpp", "-x", GENERATED, "-i", "-1", "--csv", *paths])
    for row in csv.reader(listing.splitlines()):
        measured, path, name, line = int(row[1]), row[6], row[7], row[9]
        if measured > limit:
            print(f"{path}:{line}: `{name}` is too complex ({measured} > {limit})")


def dead(paths):
    listing = output_of(["cppcheck", "--quiet", "--enable=unusedFunction", "--std=c++17", "--language=c++",
                         "--check-level=reduced", "-I", "src/core", "--template={file}:{line}: [{id}] {message}", *paths])
    for line in listing.splitlines():
        if DEAD.match(line) and line.startswith(paths[0] + "/"):
            print(line)


def main(arguments):
    if len(arguments) >= 3 and arguments[0] == "complexity" and arguments[1].isdigit():
        complexity(int(arguments[1]), arguments[2:])
    elif len(arguments) >= 2 and arguments[0] == "dead":
        dead(arguments[1:])
    else:
        print(__doc__.strip(), file=sys.stderr)
        return 64
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
