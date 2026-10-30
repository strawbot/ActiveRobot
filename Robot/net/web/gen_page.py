#!/usr/bin/env python3
"""
gen_page.py — turn robot_page.html into a C file holding the complete HTTP
response (status line, headers, body) for Robot/net/web.

    python3 gen_page.py robot_page.html robot_page.c

The output defines `const http_response_t robot_page_response`. Leading
whitespace and whole-line `//` comments inside the page are dropped to save
flash; line breaks stay, so scripts that rely on them still work. The file is
only rewritten when its content changes, so an unchanged page does not
trigger a recompile.
"""
import sys

HEADER = ("HTTP/1.0 200 OK\r\n"
          "Content-Type: text/html; charset=utf-8\r\n"
          "Cache-Control: no-cache\r\n"
          "Connection: close\r\n"
          "\r\n")


def c_literal(text):
    out = []
    for ch in text:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ord(ch) < 32 or ord(ch) > 126:
            raise SystemExit("gen_page.py: non-ASCII or control character %r; use an HTML entity" % ch)
        else:
            out.append(ch)
    return "".join(out)


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    lines = []
    for raw in open(src, encoding="utf-8").read().splitlines():
        line = raw.strip()
        if not line or line.startswith("//"):
            continue
        lines.append(line)
    body = "\n".join(lines) + "\n"

    # The header's CR LF pairs are emitted as escapes in one literal.
    parts = ['    "' + HEADER.replace("\r", "\\r").replace("\n", "\\n") + '"']
    for line in lines:
        parts.append('    "%s"' % c_literal(line + "\n"))

    text = ("// Generated from %s by Robot/net/web/gen_page.py -- do not edit.\n"
            '#include "http_server.h"\n\n'
            "static const char page[] =\n%s;\n\n"
            "const http_response_t robot_page_response = { page, sizeof(page) - 1 };\n"
            % (src.replace("\\", "/").split("/")[-1], "\n".join(parts)))
    try:
        if open(dst).read() == text:
            return
    except OSError:
        pass
    with open(dst, "w") as f:
        f.write(text)
    print("gen_page.py: %s -> %s (%d bytes of page)" % (src, dst, len(HEADER) + len(body)))


main()
