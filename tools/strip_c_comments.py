#!/usr/bin/env python3

from pathlib import Path
import re
import sys


TOKEN = re.compile(
    r"//(?:\\\n|[^\n])*"
    r"|/\*.*?\*/"
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'",
    re.S,
)


def blank(match):
    token = match.group(0)
    if not token.startswith("/"):
        return token
    return "\n" * token.count("\n") or " "


def trim(line):
    trimmed = line.rstrip(" \t")
    # Trimming blanks after a backslash would turn it into a line splice.
    if trimmed != line and trimmed.endswith("\\"):
        return line
    return trimmed


def strip(source):
    stripped = "\n".join(trim(line) for line in TOKEN.sub(blank, source).split("\n"))
    if stripped.count("\n") != source.count("\n"):
        raise ValueError("line count changed")
    return stripped


def main(paths):
    for name in paths:
        path = Path(name)
        with path.open(encoding="utf-8", newline="") as handle:
            source = handle.read()
        try:
            stripped = strip(source)
        except ValueError as exc:
            print(f"strip-c-comments: {path}: {exc}", file=sys.stderr)
            return 1
        with path.open("w", encoding="utf-8", newline="") as handle:
            handle.write(stripped)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
