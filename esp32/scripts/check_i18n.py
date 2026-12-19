#!/usr/bin/env python3
"""Lists screen texts that have no German translation in src/i18n_de.cpp.

Looks at the English texts passed to T(), TF() and TN(), and at those that the widgets
translate themselves: hint() return values, titles, button labels, menu options, message
and confirm texts, TextView headers and field labels, ListView empty texts.

    python3 scripts/check_i18n.py      (from esp32/; exit status 1 when texts are missing)
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "src"

STRING = r'"(?:[^"\\]|\\.)*"'
LITERALS = rf'{STRING}(?:\s*{STRING})*'   # adjacent literals are one string


def unquote(lits):
    parts = re.findall(STRING, lits)
    return "".join(bytes(p[1:-1], "utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")
                   for p in parts)


def strip_comments(code):
    code = re.sub(r"/\*.*?\*/", "", code, flags=re.S)
    return re.sub(rf'({STRING})|//[^\n]*', lambda m: m.group(1) or "", code)


def translations():
    code = strip_comments((SRC / "i18n_de.cpp").read_text())
    return {unquote(m.group(1)) for m in re.finditer(rf'\{{\s*({STRING})\s*,\s*{STRING}\s*\}}', code)}


# Calls whose string arguments are shown translated
CALLS = r'\b(?:T|TF|TN|draw_title|draw_button|make_message|make_confirm|make_menu|add_header|add_field|' \
        r'show_progress|draw_section_header)\s*\('
# Other places: `return "..."` in hint(), empty_text = "...", option lists
OTHER = [
    re.compile(rf'hint\(\)[^{{]*\{{\s*return\s+([^;]*);'),
    re.compile(rf'empty_text\s*=\s*({LITERALS})'),
    re.compile(rf'options(?:\.push_back\(|\s*=\s*\{{)([^;]*);'),
]


def call_args(code, start):
    """The text inside the parentheses of the call that opens at `start`."""
    depth = 0
    i = start
    while i < len(code):
        c = code[i]
        if c == '"':
            i = re.match(STRING, code[i:]).end() + i
            continue
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return code[start + 1:i]
        i += 1
    return ""


def shown_texts(path):
    code = strip_comments(path.read_text())
    found = []
    for m in re.finditer(CALLS, code):
        args = call_args(code, m.end() - 1)
        # Only literals at the top level of the arguments, not those of nested calls
        # (those are found on their own) or of string concatenation with values
        for lit in re.finditer(LITERALS, args):
            before = args[:lit.start()].rstrip()
            after = args[lit.end():].lstrip()
            if before.endswith(("+", "==", "!=")) or after.startswith(("+", "==", "!=")):
                continue
            depth = before.count("(") - before.count(")")
            if depth == 0:
                found.append(unquote(lit.group(0)))
    for pattern in OTHER:
        for m in pattern.finditer(code):
            found += [unquote(l) for l in re.findall(LITERALS, m.group(1))]
    return found


def main():
    known = translations()
    missing = {}
    files = sorted(list(SRC.rglob("*.cpp")) + list(SRC.rglob("*.h")))
    for path in files:
        if path.name.startswith("i18n") or path.parent.name == "net" and path.name == "web.cpp":
            continue
        for text in shown_texts(path):
            if re.search(r"[A-Za-z]{2}", text) and text not in known:
                missing.setdefault(text, path.relative_to(ROOT))
    for text, where in sorted(missing.items(), key=lambda kv: str(kv[1])):
        print(f"{where}: {text!r}")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
