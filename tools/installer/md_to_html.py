#!/usr/bin/env python3
"""md_to_html.py — the User Manual as one self-contained HTML page, for the beta installer.

    md_to_html.py <in.md> <out.html> [title]

Covers the Markdown the manual uses (headings, paragraphs, nested lists, tables, fenced code,
bold, italic, inline code, links, rules, blockquotes); not a general converter. Standard library
only, so building the installer needs nothing extra. Links to other repo files become plain text
(they don't exist on the tester's Mac); in-page anchors (#...) keep working.
"""
import html
import re
import sys


def slug(text):
    text = re.sub(r"[*`_]", "", text).strip().lower()
    return re.sub(r"[^\w\- ]", "", text).replace(" ", "-")


def inline(text):
    text = html.escape(text, quote=False)
    code = []

    def keep(m):
        code.append("<code>" + m.group(1) + "</code>")
        return f"\x00{len(code) - 1}\x00"

    text = re.sub(r"`([^`]+)`", keep, text)

    def link(m):
        label, target = m.group(1), m.group(2)
        if target.startswith("#") or target.startswith("http"):
            return f'<a href="{target}">{label}</a>'
        return label

    text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", link, text)
    text = re.sub(r"\*\*(.+?)\*\*", r"<b>\1</b>", text)
    text = re.sub(r"(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])", r"<i>\1</i>", text)
    return re.sub(r"\x00(\d+)\x00", lambda m: code[int(m.group(1))], text)


def convert(lines):
    out, i = [], 0
    stack = []  # open list indents
    para = []

    def flush_para():
        if para:
            out.append("<p>" + inline(" ".join(para)) + "</p>")
            para.clear()

    def close_lists(to_indent=-1):
        while stack and stack[-1][0] > to_indent:
            out.append(f"</li></{stack.pop()[1]}>")

    while i < len(lines):
        line = lines[i].rstrip("\n")
        stripped = line.strip()
        indent = len(line) - len(line.lstrip(" "))
        if stripped.startswith("```"):
            flush_para()
            body = []
            i += 1
            while i < len(lines) and not lines[i].strip().startswith("```"):
                body.append(lines[i].rstrip("\n")[indent:] if lines[i][:indent].isspace() else lines[i].rstrip("\n"))
                i += 1
            out.append("<pre><code>" + html.escape("\n".join(body)) + "</code></pre>")
            i += 1
            continue
        if not stripped:
            flush_para()
            i += 1
            continue
        m = re.match(r"(#{1,6})\s+(.*)", stripped)
        if m and indent == 0:
            flush_para(); close_lists()
            level = len(m.group(1))
            out.append(f'<h{level} id="{slug(m.group(2))}">{inline(m.group(2))}</h{level}>')
            i += 1
            continue
        if stripped == "---" and indent == 0:
            flush_para(); close_lists()
            out.append("<hr>")
            i += 1
            continue
        if stripped.startswith("|") and indent == 0:
            flush_para(); close_lists()
            rows = []
            while i < len(lines) and lines[i].strip().startswith("|"):
                rows.append([c.strip() for c in lines[i].strip().strip("|").split("|")])
                i += 1
            out.append("<table><thead><tr>" + "".join(f"<th>{inline(c)}</th>" for c in rows[0]) + "</tr></thead><tbody>")
            for r in rows[2:]:
                out.append("<tr>" + "".join(f"<td>{inline(c)}</td>" for c in r) + "</tr>")
            out.append("</tbody></table>")
            continue
        if stripped.startswith(">") and indent == 0:
            flush_para(); close_lists()
            quote = []
            while i < len(lines) and lines[i].strip().startswith(">"):
                quote.append(lines[i].strip()[1:].strip())
                i += 1
            out.append("<blockquote>" + "<br>".join(inline(q) for q in quote) + "</blockquote>")
            continue
        m = re.match(r"(\s*)([-*]|\d+\.)\s+(.*)", line)
        if m:
            flush_para()
            kind = "ol" if m.group(2)[0].isdigit() else "ul"
            if stack and stack[-1][0] > indent:
                close_lists(indent)
            if stack and stack[-1][0] == indent:
                out.append("</li><li>")
            else:
                out.append(f"<{kind}><li>")
                stack.append((indent, kind))
            out.append(inline(m.group(3)))
            i += 1
            continue
        if stack and indent > stack[-1][0]:
            out.append(" " + inline(stripped))  # continuation of a list item
            i += 1
            continue
        close_lists()
        para.append(stripped)
        i += 1
    flush_para(); close_lists()
    return "\n".join(out)


STYLE = """
:root { color-scheme: light dark; --fg:#1d1d1f; --bg:#fff; --muted:#f2f2f4; --line:#d8d8dc; --accent:#0a7d78; }
@media (prefers-color-scheme: dark) { :root { --fg:#ececee; --bg:#1c1c1e; --muted:#2a2a2d; --line:#3a3a3e; --accent:#4cc9c0; } }
body { font: 15px/1.55 -apple-system, Helvetica, sans-serif; color: var(--fg); background: var(--bg);
       max-width: 820px; margin: 0 auto; padding: 24px 16px 64px; }
h1, h2, h3 { line-height: 1.25; } h2 { margin-top: 2em; border-bottom: 1px solid var(--line); padding-bottom: 4px; }
a { color: var(--accent); }
code { background: var(--muted); padding: 1px 4px; border-radius: 4px; font-size: 0.92em; }
pre { background: var(--muted); padding: 10px 12px; border-radius: 6px; overflow-x: auto; }
pre code { background: none; padding: 0; }
table { border-collapse: collapse; width: 100%; margin: 12px 0; display: block; overflow-x: auto; }
th, td { border: 1px solid var(--line); padding: 6px 8px; text-align: left; vertical-align: top; }
th { background: var(--muted); }
blockquote { border-left: 3px solid var(--accent); margin: 12px 0; padding: 4px 12px; background: var(--muted); }
hr { border: 0; border-top: 1px solid var(--line); margin: 2em 0; }
"""


def main():
    src, dst = sys.argv[1], sys.argv[2]
    title = sys.argv[3] if len(sys.argv) > 3 else "XFADE User Manual"
    with open(src, encoding="utf-8") as f:
        body = convert(f.readlines())
    with open(dst, "w", encoding="utf-8") as f:
        f.write(f'<!doctype html>\n<html lang="en"><head><meta charset="utf-8">'
                f'<meta name="viewport" content="width=device-width, initial-scale=1">'
                f"<title>{html.escape(title)}</title><style>{STYLE}</style></head>\n<body>\n{body}\n</body></html>\n")


if __name__ == "__main__":
    main()
