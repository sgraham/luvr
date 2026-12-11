#!/usr/bin/env python3

# Builds the reference manual as 80 column text and as a single HTML page, and
# checks its examples with luv.
#
# makedoc.py [--luv <luv>] [--wine] [--out <dir>] <manual.luv>
#
# Writes <dir>/luv.txt and <dir>/luv.html. With --luv, the examples are also
# checked, and the exit status is 1 if any of them fail. --wine runs <luv>
# with wine.
#
# The manual is written as .luv files, so that every example in it is parsed
# and checked by the compiler. A line that starts with '#' in column 0 is part
# of the text. Everything else is code, and is shown as it's written.
#
#   #= Title [status]      A chapter. #== is a section, #=== a subsection.
#                          The status is optional, and is one of STATUSES.
#   # Text                 Prose. Lines are joined into paragraphs, and
#                          paragraphs are separated by an empty '#' line.
#   # - Item               A list item. Its continuation lines are indented
#                          by two spaces.
#   #     code             A snippet that's shown but not compiled, indented
#                          by four spaces after the '#'.
#   #- Text                Left out of the manual, for notes to its authors
#                          and to the implementers of a library.
#   #! Message             An example that must fail to compile with Message.
#                          It's the snippet that follows.
#   #> Text                The output expected from the example functions in
#                          the code just above.
#   #@ directive           Only in the root file, see below.
#
# In prose, {Heading} refers to a heading, ignoring case, and {name} to a
# declaration in a library chapter, such as {str.join}. A heading that isn't
# unique can be qualified with the titles above it, as {Types/Overview}.
# Text in backquotes is code, and braces in it are left alone. Braces outside
# of backquotes have to be refs. **Text** is emphasized, as italics in HTML and
# as _text_ in the text output.
#
# The root file lists the chapters in order:
#
#   #@ title The luv reference manual
#   #@ part Introduction
#   import "intro"
#   #@ api ../src/prelude.luv
#   #@ appendices
#   import "grammar"
#
# Each import is a chapter file, so that `luv parse <manual.luv>` checks the
# whole manual. #@ api includes a library file as a chapter. Its declarations
# become entries, each with its signature and the comment directly above it.
# Bodies aren't shown. Names that start with '_' are left out, except for
# dunder methods, and so are top-level foreign functions. Chapters are numbered
# in order, and are lettered after #@ appendices.
#
# Every top-level `def example_name():` in a chapter is run with luv il, and
# its output is compared with the #> lines after it, or with nothing if there
# aren't any. A chapter that luv il can't emit yet is only checked.

import argparse
import dataclasses
import html
import os
import posixpath
import re
import subprocess
import sys
import textwrap
from typing import Optional

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_test  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WIDTH = 78
CODE_INDENT = "    "
STATUSES = {
    "check": "checked by the compiler, but can't run yet",
    "design": "decided, but not implemented",
    "open": "not decided yet",
}


class DocError(Exception):
    pass


@dataclasses.dataclass
class Loc:
    path: str
    line: int

    def __str__(self):
        return f"{self.path}:{self.line}"


@dataclasses.dataclass
class Heading:
    loc: Loc
    level: int
    title: str
    status: Optional[str] = None
    # The declared name when the heading is a library entry.
    entry: Optional[str] = None
    # Titles from the chapter down to this heading, used to resolve refs.
    path: tuple = ()
    number: str = ""
    anchor: str = ""


@dataclasses.dataclass
class Part:
    loc: Loc
    title: str
    number: str = ""


@dataclasses.dataclass
class Para:
    loc: Loc
    text: str
    item: bool = False


@dataclasses.dataclass
class Snippet:
    loc: Loc
    lines: list


@dataclasses.dataclass
class Code:
    loc: Loc
    lines: list
    examples: list = dataclasses.field(default_factory=list)
    output: Optional[list] = None


@dataclasses.dataclass
class ErrorExample:
    loc: Loc
    message: str
    lines: list


@dataclasses.dataclass
class Signature:
    loc: Loc
    lines: list


@dataclasses.dataclass
class Chapter:
    path: str
    blocks: list
    library: bool


@dataclasses.dataclass
class Manual:
    title: str
    front: list
    chapters: list
    # Index into chapters of the first appendix, or None.
    appendix_start: Optional[int]
    parts: dict


# One classified source line. kind is one of heading, hide, directive, error,
# output, text, blank, or code.
@dataclasses.dataclass
class Line:
    loc: Loc
    kind: str
    text: str
    level: int = 0
    status: Optional[str] = None


def classify(path, src):
    lines = []
    for i, raw in enumerate(src.split("\n"), 1):
        loc = Loc(path, i)
        raw = raw.rstrip()
        if not raw.startswith("#"):
            lines.append(Line(loc, "blank" if not raw else "code", raw))
            continue
        marker = raw[1:2]
        rest = raw[2:].strip()
        if marker == "=":
            m = re.match(r"^(=*)\s*(.*?)(?:\s+\[(\w+)\])?$", raw[1:])
            level = len(m.group(1))
            if level > 3:
                raise DocError(f"{loc}: headings go to three levels, #===")
            status = m.group(3)
            if status and status not in STATUSES:
                raise DocError(f"{loc}: unknown status [{status}], expected one of "
                               f"{', '.join(STATUSES)}")
            if not m.group(2):
                raise DocError(f"{loc}: heading has no title")
            lines.append(Line(loc, "heading", m.group(2), level, status))
        elif marker == "-":
            lines.append(Line(loc, "hide", rest))
        elif marker == "@":
            lines.append(Line(loc, "directive", rest))
        elif marker == "!":
            lines.append(Line(loc, "error", rest))
        elif marker == ">":
            lines.append(Line(loc, "output", raw[3:] if raw[2:3] == " " else raw[2:]))
        elif marker in ("", " "):
            lines.append(Line(loc, "text", raw[2:]))
        else:
            raise DocError(f"{loc}: unknown marker '#{marker}', expected a space after '#'")
    while lines and lines[-1].kind == "blank":
        lines.pop()
    return [l for l in lines if l.kind != "hide"]


# Prose lines, with the '# ' removed, to paragraphs, list items, and snippets.
def parse_text(lines):
    blocks = []
    cur = None
    for line in lines:
        text = line.text
        if text.startswith(CODE_INDENT):
            if not isinstance(cur, Snippet):
                cur = Snippet(line.loc, [])
                blocks.append(cur)
            cur.lines.append(text[len(CODE_INDENT):])
        elif not text:
            if isinstance(cur, Snippet):
                cur.lines.append("")
            else:
                cur = None
        elif text.startswith("- "):
            cur = Para(line.loc, text[2:], item=True)
            blocks.append(cur)
        elif isinstance(cur, Para) and (not cur.item or text.startswith("  ")):
            cur.text += " " + text.strip()
        else:
            cur = Para(line.loc, text.strip())
            blocks.append(cur)
    for b in blocks:
        if isinstance(b, Snippet):
            while b.lines and not b.lines[-1]:
                b.lines.pop()
    return blocks


# Returns the lines of a top-level declaration's header, up to the ':' that
# starts its body, or to the end of the declaration if it has none.
def decl_header(lines):
    text = "\n".join(lines)
    depth = 0
    in_str = False
    i = 0
    while i < len(text):
        c = text[i]
        if in_str:
            if c == "\\":
                i += 1
            elif c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif depth == 0 and c in ":\n":
            break
        i += 1
    return [l.rstrip() for l in text[:i].split("\n")]


def decl_name(header, loc):
    flat = " ".join(l.strip() for l in header)
    m = re.match(r"struct\s+(\w+)", flat)
    if m:
        return m.group(1)
    receiver = None
    m = re.match(r"on\s+(\w+)(?:\{[^}]*\})?\s+(.*)$", flat)
    if m:
        receiver, flat = m.group(1), m.group(2)
    if re.match(r"(def|foreign)\b", flat):
        # A protocol method's name is '$' followed by a word or an operator.
        m = re.search(r"(\$(?:\w+|==|\[\]|\+|<)|\w+)\s*(?:\{[^}]*\})?\s*\(", flat)
        if m:
            return f"{receiver}.{m.group(1)}" if receiver else m.group(1)
    m = re.match(r"(?:.*\s)?(\w+)\s*=", flat)
    if m and not receiver:
        return m.group(1)
    raise DocError(f"{loc}: can't find the name of this declaration")


def is_hidden(name):
    last = name.split(".")[-1]
    return last.startswith("_") and not (last.startswith("__") and last.endswith("__"))


# A struct's signature includes its public fields, and the comments directly
# above them.
def struct_signature(header, body):
    shown = []
    comments = []
    for line in body:
        stripped = line.strip()
        if not stripped or line.startswith(CODE_INDENT + " "):
            comments = []
            continue
        if stripped.startswith("#-"):
            continue
        if stripped.startswith("#"):
            comments.append(line)
            continue
        m = re.match(r"^.*?(\w+)\s*(=.*)?$", stripped)
        if not is_hidden(m.group(1)):
            shown += comments + [line]
        comments = []
    if not shown:
        return header
    return header[:-1] + [header[-1] + ":"] + shown


def library_entries(lines, doc, level):
    decls = []
    for line in lines:
        if line.kind == "code" and not line.text.startswith((" ", "\t")):
            decls.append([line])
        elif decls:
            decls[-1].append(line)
    blocks = []
    for i, decl in enumerate(decls):
        loc = decl[0].loc
        text = [l.text for l in decl]
        # Top-level foreign functions are how a library calls C, so they're
        # not part of its interface.
        if text[0].startswith(("import ", "foreign ")):
            continue
        header = decl_header(text)
        name = decl_name(header, loc)
        if is_hidden(name):
            continue
        if text[0].startswith("struct "):
            header = struct_signature(header, text[len(header):])
        blocks.append(Heading(loc, level, name, entry=name))
        blocks.append(Signature(loc, header))
        if i == 0:
            blocks += doc
    return blocks


def code_block(lines):
    code = Code(lines[0].loc, [l.text for l in lines])
    for line in lines:
        m = re.match(r"def\s+(?:(.*)\s+)?(example_\w+)\s*\((.*)\)\s*:", line.text)
        if m:
            if m.group(1) or m.group(3).strip():
                raise DocError(f"{line.loc}: example functions take no arguments and return "
                               "nothing")
            code.examples.append(m.group(2))
    return code


def parse_chapter(path, library):
    lines = classify(path, open(path, encoding="utf-8").read())
    blocks = []
    level = 0
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.kind == "blank":
            i += 1
        elif line.kind == "heading":
            if line.level > level + 1:
                raise DocError(f"{line.loc}: heading skips a level")
            level = line.level
            blocks.append(Heading(line.loc, line.level, line.text, line.status))
            i += 1
        elif line.kind == "directive":
            raise DocError(f"{line.loc}: #@ is only allowed in the root file")
        elif line.kind == "error":
            j = i + 1
            while j < len(lines) and lines[j].kind == "text" and (
                    lines[j].text.startswith(CODE_INDENT) or not lines[j].text):
                j += 1
            snippet = parse_text(lines[i + 1:j])
            if len(snippet) != 1:
                raise DocError(f"{line.loc}: #! needs a snippet after it, indented by four "
                               "spaces after the '#'")
            blocks.append(ErrorExample(line.loc, line.text, snippet[0].lines))
            i = j
        elif line.kind == "output":
            j = i
            while j < len(lines) and lines[j].kind == "output":
                j += 1
            prev = blocks[-1] if blocks else None
            if not isinstance(prev, Code) or not prev.examples or prev.output is not None:
                raise DocError(f"{line.loc}: #> has to follow code with an example function")
            prev.output = [l.text for l in lines[i:j]]
            i = j
        elif line.kind == "text":
            j = i
            while j < len(lines) and lines[j].kind == "text":
                j += 1
            doc = parse_text(lines[i:j])
            i = j
            # In a library, a comment directly above a declaration documents it.
            if library and i < len(lines) and lines[i].kind == "code":
                continue_at = code_group(lines, i)
                if level == 0:
                    raise DocError(f"{lines[i].loc}: declarations need a heading above them")
                blocks += library_entries(lines[i:continue_at], doc, level + 1)
                i = continue_at
            else:
                blocks += doc
        else:
            j = code_group(lines, i)
            if library:
                if level == 0:
                    raise DocError(f"{line.loc}: declarations need a heading above them")
                blocks += library_entries(lines[i:j], [], level + 1)
            else:
                blocks.append(code_block(lines[i:j]))
            i = j
    return Chapter(path, blocks, library)


# Code continues over blank lines, and ends at the next '#' line in column 0
# or at the end of the file. Returns the index after its last code line.
def code_group(lines, i):
    end = i
    j = i
    while j < len(lines) and lines[j].kind in ("code", "blank"):
        if lines[j].kind == "code":
            end = j + 1
        j += 1
    return end


def parse_manual(path):
    lines = classify(path, open(path, encoding="utf-8").read())
    root = os.path.dirname(path)
    manual = Manual("", [], [], None, {})
    text = []
    for line in lines:
        if line.kind == "text":
            text.append(line)
            continue
        if text:
            manual.front += parse_text(text)
            text = []
        if line.kind == "blank":
            continue
        if line.kind == "directive":
            word, _, arg = line.text.partition(" ")
            arg = arg.strip()
            if word == "title":
                manual.title = arg
            elif word == "part":
                manual.parts[len(manual.chapters)] = Part(line.loc, arg)
            elif word == "api":
                # Paths given to luv always use '/', even on Windows.
                manual.chapters.append(parse_chapter(posixpath.join(root, arg), library=True))
            elif word == "appendices":
                manual.appendix_start = len(manual.chapters)
            else:
                raise DocError(f"{line.loc}: unknown directive #@ {word}")
            continue
        m = re.match(r'import\s+"([^"]+)"\s*$', line.text)
        if line.kind != "code" or not m:
            raise DocError(f"{line.loc}: the root file has only #@ directives, prose, and "
                           "imports")
        chapter_path = posixpath.join(root, m.group(1) + ".luv")
        manual.chapters.append(parse_chapter(chapter_path, library=False))
    if text:
        manual.front += parse_text(text)
    if not manual.title:
        raise DocError(f"{path}: missing #@ title")
    return manual


def roman(n):
    out = ""
    for value, digits in ((10, "X"), (9, "IX"), (5, "V"), (4, "IV"), (1, "I")):
        while n >= value:
            out += digits
            n -= value
    return out


def slug(text):
    return re.sub(r"[^a-z0-9_.]+", "-", text.lower()).strip("-")


# Numbers the headings and parts, and gives each heading an anchor and the
# path of titles used to resolve refs. Returns every heading in order.
def number(manual):
    headings = []
    anchors = set()
    nchapter = 0
    nappendix = 0
    nparts = 0
    for ci, chapter in enumerate(manual.chapters):
        if ci in manual.parts:
            nparts += 1
            manual.parts[ci].number = roman(nparts)
        label = None
        counts = []
        titles = []
        for b in chapter.blocks:
            if not isinstance(b, Heading):
                continue
            if b.level == 1:
                if manual.appendix_start is not None and ci >= manual.appendix_start:
                    nappendix += 1
                    label = chr(ord("A") + nappendix - 1)
                else:
                    nchapter += 1
                    label = str(nchapter)
                counts = []
                titles = []
            elif label is None:
                raise DocError(f"{b.loc}: chapter files start with a #= heading")
            else:
                depth = b.level - 1
                counts = counts[:depth] + [0] * (depth - len(counts))
                counts[depth - 1] += 1
            titles = titles[:b.level - 1] + [b.title]
            b.number = ".".join([label] + [str(n) for n in counts])
            b.path = tuple(titles)
            anchor = b.entry or slug(b.title)
            if anchor in anchors:
                anchor = slug(b.number + "-" + b.title)
            anchors.add(anchor)
            b.anchor = anchor
            headings.append(b)
    return headings


def resolve(headings, ref, loc):
    for h in headings:
        if h.entry == ref:
            return h
    parts = [p.strip().casefold() for p in ref.split("/")]
    found = [
        h for h in headings
        if len(h.path) >= len(parts) and [t.casefold() for t in h.path[-len(parts):]] == parts
    ]
    if not found:
        raise DocError(f"{loc}: unknown ref {{{ref}}}")
    # A ref that matches headings in several files means the one in its own
    # file, if there's exactly one there.
    if len(found) > 1:
        local = [h for h in found if h.loc.path == loc.path]
        if len(local) == 1:
            return local[0]
    if len(found) > 1:
        options = ", ".join("{" + "/".join(h.path) + "}" for h in found)
        raise DocError(f"{loc}: ambiguous ref {{{ref}}}, could be {options}")
    return found[0]


# Renders prose with refs and code spans, as text or as HTML. In text, spaces
# in code spans and before ref numbers are non-breaking, so that wrapping
# doesn't split them.
def inline(text, loc, headings, as_html):
    out = []
    for i, piece in enumerate(re.split(r"(`[^`]*`)", text)):
        if i % 2:
            if as_html:
                out.append(f"<code>{html.escape(piece[1:-1])}</code>")
            else:
                out.append(piece.replace(" ", "\xa0"))
            continue
        if "`" in piece:
            raise DocError(f"{loc}: unmatched backquote")
        for j, span in enumerate(re.split(r"(\*\*.+?\*\*)", piece)):
            if j % 2:
                body = inline_refs(span[2:-2], loc, headings, as_html)
                out.append(f"<em>{body}</em>" if as_html else f"_{body}_")
                continue
            if "**" in span:
                raise DocError(f"{loc}: unmatched **")
            out.append(inline_refs(span, loc, headings, as_html))
    return "".join(out)


def inline_refs(text, loc, headings, as_html):
    out = []
    for i, part in enumerate(re.split(r"(\{[^{}]*\})", text)):
        if i % 2:
            ref = part[1:-1]
            h = resolve(headings, ref, loc)
            # The titles that qualify a ref are only there to find it.
            label = ref.split("/")[-1].strip()
            if as_html:
                out.append(f'<a href="#{h.anchor}">{html.escape(label)}</a>')
            else:
                out.append(f"{label}\xa0({h.number})")
            continue
        if "{" in part or "}" in part:
            raise DocError(f"{loc}: braces in prose have to be refs, or be in backquotes")
        out.append(html.escape(part) if as_html else part)
    return "".join(out)


def fill(text, indent="", hanging=""):
    lines = textwrap.wrap(text,
                          WIDTH,
                          initial_indent=indent,
                          subsequent_indent=hanging,
                          break_long_words=False,
                          break_on_hyphens=False)
    return [l.replace("\xa0", " ") for l in lines]


def code_lines(lines, loc, indent=CODE_INDENT):
    out = []
    for i, line in enumerate(lines):
        if len(indent + line) > WIDTH:
            raise DocError(f"{Loc(loc.path, loc.line + i)}: code is wider than "
                           f"{WIDTH - len(indent)} columns")
        out.append((indent + line).rstrip())
    return out


def with_status(text, status):
    if not status:
        return text
    tag = f"[{status}]"
    return text + " " * max(1, WIDTH - len(text) - len(tag)) + tag


def entries_of(manual):
    return sorted(
        (b for c in manual.chapters for b in c.blocks if isinstance(b, Heading) and b.entry),
        key=lambda h: h.entry.casefold())


def render_txt(manual, headings):
    chunks = []
    chunks.append([manual.title.center(WIDTH).rstrip()])
    chunks += render_txt_blocks(manual.front, headings)
    toc = ["Contents", "--------"]
    listed = [
        b for c in manual.chapters for b in c.blocks
        if isinstance(b, Heading) and b.level <= 2 and not b.entry
    ]
    width = max([len(b.number) for b in listed if b.level == 2] + [0]) + 2
    for ci, chapter in enumerate(manual.chapters):
        if ci in manual.parts:
            p = manual.parts[ci]
            toc += ["", f"Part {p.number}: {p.title}", ""]
        if ci == manual.appendix_start:
            toc += ["", "Appendices", ""]
        for b in chapter.blocks:
            if isinstance(b, Heading) and b.level <= 2 and not b.entry:
                if b.level == 1:
                    line = f"  {b.number:<4}{b.title}"
                else:
                    line = f"      {b.number:<{width}}{b.title}"
                toc.append(with_status(line, b.status))
    if entries_of(manual):
        toc += ["", "Index"]
    chunks.append(toc)
    for ci, chapter in enumerate(manual.chapters):
        if ci in manual.parts:
            p = manual.parts[ci]
            chunks.append(["", f"Part {p.number}: {p.title}".center(WIDTH).rstrip()])
        if ci == manual.appendix_start:
            chunks.append(["", "Appendices".center(WIDTH).rstrip()])
        chunks += render_txt_blocks(chapter.blocks, headings)
    entries = entries_of(manual)
    if entries:
        chunks.append(["", "=" * WIDTH, "Index", "=" * WIDTH])
        lines = []
        for h in entries:
            dots = WIDTH - len(h.entry) - len(h.number) - 2
            lines.append(f"{h.entry} {'.' * dots} {h.number}")
        chunks.append(lines)
    return "\n\n".join("\n".join(c) for c in chunks) + "\n"


# Each block is a chunk of lines, and chunks are separated by a blank line,
# except between the items of a list.
def render_txt_blocks(blocks, headings):
    chunks = []
    prev = None
    for b in blocks:
        lines = render_txt_block(b, headings)
        if isinstance(b, Para) and b.item and isinstance(prev, Para) and prev.item:
            chunks[-1] += lines
        else:
            chunks.append(lines)
        prev = b
    return chunks


def render_txt_block(b, headings):
    if isinstance(b, Heading):
        line = with_status(f"{b.number}  {b.title}", b.status)
        if b.level == 1:
            return ["", "=" * WIDTH, line, "=" * WIDTH]
        if b.level == 2:
            return ["", line, "-" * len(f"{b.number}  {b.title}")]
        return [line]
    if isinstance(b, Para):
        text = inline(b.text, b.loc, headings, as_html=False)
        return fill(text, "  - ", "    ") if b.item else fill(text)
    if isinstance(b, (Snippet, Signature)):
        return code_lines(b.lines, b.loc)
    if isinstance(b, Code):
        lines = code_lines(b.lines, b.loc)
        if b.output:
            lines += ["", CODE_INDENT + "Output:"] + code_lines(b.output, b.loc, CODE_INDENT * 2)
        return lines
    if isinstance(b, ErrorExample):
        return code_lines(b.lines,
                          b.loc) + ["", *fill(f"Error: {b.message}", CODE_INDENT, CODE_INDENT * 2)]
    raise AssertionError(b)


CSS = """
body { max-width: 46rem; margin: 2rem auto; padding: 0 1rem; line-height: 1.5;
       font-family: system-ui, sans-serif; color: #222; background: #fdfdfb; }
h1.title { text-align: center; }
h1.part { text-align: center; margin-top: 4rem; font-weight: normal; }
h2 { border-bottom: 2px solid #888; padding-bottom: .2rem; margin-top: 3rem; }
h3 { border-bottom: 1px solid #ccc; }
.num { color: #777; margin-right: .6em; font-weight: normal; }
.status { float: right; font-size: .75rem; font-weight: normal; border: 1px solid #999;
          border-radius: 3px; padding: 0 .4em; color: #555; }
pre, code { font-family: ui-monospace, Menlo, Consolas, monospace; font-size: .9em; }
pre { background: #f2f2ee; padding: .6rem .8rem; overflow-x: auto; }
pre.sig { border-left: 3px solid #888; }
.label { font-size: .85em; color: #555; margin-bottom: -.6rem; }
nav ul { list-style: none; padding-left: 1.2rem; }
nav > ul { padding-left: 0; }
a { color: #1a5aa8; text-decoration: none; }
a:hover { text-decoration: underline; }
@media (prefers-color-scheme: dark) {
  body { color: #ddd; background: #1b1b1a; }
  pre { background: #262624; }
  a { color: #7fb0ec; }
  .num, .label, .status { color: #aaa; }
}
"""


def render_html(manual, headings):
    e = html.escape
    out = [
        "<!doctype html>", '<html lang="en">', '<meta charset="utf-8">',
        '<meta name="viewport" content="width=device-width, initial-scale=1">',
        f"<title>{e(manual.title)}</title>", f"<style>{CSS}</style>",
        f'<h1 class="title">{e(manual.title)}</h1>'
    ]
    out += render_html_blocks(manual.front, headings)
    out.append("<nav><h2>Contents</h2><ul>")
    for ci, chapter in enumerate(manual.chapters):
        if ci in manual.parts:
            p = manual.parts[ci]
            out.append(f"<li><b>Part {p.number}: {e(p.title)}</b></li>")
        if ci == manual.appendix_start:
            out.append("<li><b>Appendices</b></li>")
        for b in chapter.blocks:
            if isinstance(b, Heading) and b.level <= 2 and not b.entry:
                indent = "" if b.level == 1 else ' style="margin-left:1.5rem"'
                out.append(f'<li{indent}><a href="#{b.anchor}">{e(b.number)} '
                           f"{e(b.title)}</a></li>")
    if entries_of(manual):
        out.append('<li><a href="#index">Index</a></li>')
    out.append("</ul></nav>")
    for ci, chapter in enumerate(manual.chapters):
        if ci in manual.parts:
            p = manual.parts[ci]
            out.append(f'<h1 class="part">Part {p.number}: {e(p.title)}</h1>')
        if ci == manual.appendix_start:
            out.append('<h1 class="part">Appendices</h1>')
        out += render_html_blocks(chapter.blocks, headings)
    entries = entries_of(manual)
    if entries:
        out.append('<h2 id="index">Index</h2><ul>')
        for h in entries:
            out.append(f'<li><a href="#{h.anchor}"><code>{e(h.entry)}</code></a> '
                       f'<span class="num">{h.number}</span></li>')
        out.append("</ul>")
    return "\n".join(out) + "\n"


def render_html_blocks(blocks, headings):
    e = html.escape
    out = []
    in_list = False
    for b in blocks:
        item = isinstance(b, Para) and b.item
        if in_list and not item:
            out.append("</ul>")
        if item and not in_list:
            out.append("<ul>")
        in_list = item
        if isinstance(b, Heading):
            tag = f"h{min(b.level + 1, 6)}"
            status = (f'<span class="status" title="{e(STATUSES[b.status])}">{b.status}</span>'
                      if b.status else "")
            title = f"<code>{e(b.title)}</code>" if b.entry else e(b.title)
            out.append(f'<{tag} id="{b.anchor}">{status}<span class="num">{b.number}</span>'
                       f"{title}</{tag}>")
        elif isinstance(b, Para):
            text = inline(b.text, b.loc, headings, as_html=True)
            out.append(f"<li>{text}</li>" if item else f"<p>{text}</p>")
        elif isinstance(b, Signature):
            out.append(f'<pre class="sig">{e(chr(10).join(b.lines))}</pre>')
        elif isinstance(b, (Snippet, Code)):
            out.append(f"<pre>{e(chr(10).join(b.lines))}</pre>")
            if isinstance(b, Code) and b.output:
                out.append('<p class="label">Output:</p>')
                out.append(f"<pre>{e(chr(10).join(b.output))}</pre>")
        elif isinstance(b, ErrorExample):
            out.append(f"<pre>{e(chr(10).join(b.lines))}</pre>")
            out.append(f'<p class="label">Error: {e(b.message)}</p>')
    if in_list:
        out.append("</ul>")
    return out


# The prelude is parsed as module 0 of every program, so it's already checked,
# and it can't be parsed as an ordinary module.
def is_prelude(path):
    return os.path.samefile(path, os.path.join(REPO, "src", "prelude.luv"))


# Returns a list of failures, and counts of what was run.
def check(manual, root_path, luv, out):
    failures = []
    counts = {"run": 0, "skipped": 0, "errors": 0}
    r = subprocess.run(luv + ["parse", "-q", root_path], capture_output=True, text=True)
    if r.returncode != 0:
        failures.append(r.stderr.rstrip())
        return failures, counts
    for chapter in manual.chapters:
        if chapter.library and not is_prelude(chapter.path):
            r = subprocess.run(luv + ["parse", "-q", chapter.path], capture_output=True, text=True)
            if r.returncode != 0:
                failures.append(r.stderr.rstrip())
        codes = [b for b in chapter.blocks if isinstance(b, Code) and b.examples]
        if codes:
            check_examples(luv, chapter.path, codes, failures, counts)
        for b in chapter.blocks:
            if isinstance(b, ErrorExample):
                check_error(luv, out, b, failures)
                counts["errors"] += 1
    return failures, counts


def check_examples(luv, path, codes, failures, counts):
    nexamples = sum(len(c.examples) for c in codes)
    r = subprocess.run(luv + ["il", path], capture_output=True, text=True)
    if r.returncode != 0:
        if re.search(r"(isn't|aren't) supported yet\.$", r.stderr.rstrip()):
            counts["skipped"] += nexamples
            return
        failures.append(f"{path}: luv il failed\n{r.stderr.rstrip()}")
        return
    for code in codes:
        for name in code.examples:
            _, output, error = check_test.interpret(r.stdout, name)
            counts["run"] += 1
            if error:
                failures.append(f"{code.loc}: {name} failed\n{error.rstrip()}")
                continue
            got = [l.rstrip() for l in output.splitlines()]
            want = [l.rstrip() for l in code.output or []]
            if got != want:
                failures.append(f"{code.loc}: {name} printed the wrong output\n"
                                f"{check_test.indent(chr(10).join(want), '  want: ')}\n"
                                f"{check_test.indent(chr(10).join(got), '   got: ')}")


def check_error(luv, out, example, failures):
    stem = os.path.splitext(os.path.basename(example.loc.path))[0]
    path = posixpath.join(out, "errors", f"{stem}_{example.loc.line}.luv")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(example.lines) + "\n")
    r = subprocess.run(luv + ["parse", "-q", path], capture_output=True, text=True)
    # The error can be followed by a note, so it isn't always the last line.
    m = re.search(r"\^ error: (.*)$", r.stderr, re.MULTILINE)
    got = m.group(1) if m else ""
    if r.returncode != 1 or got != example.message:
        failures.append(f"{example.loc}: expected the error: {example.message}\n"
                        f"{check_test.indent(r.stderr.rstrip() or '(compiled)', '  got: ')}")


def write(path, text):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--luv")
    ap.add_argument("--wine", action="store_true")
    ap.add_argument("--out", default=".")
    ap.add_argument("manual")
    args = ap.parse_args()
    try:
        manual = parse_manual(args.manual)
        headings = number(manual)
        write(os.path.join(args.out, "luv.txt"), render_txt(manual, headings))
        write(os.path.join(args.out, "luv.html"), render_html(manual, headings))
    except (DocError, OSError) as err:
        sys.exit(f"makedoc: {err}")
    if not args.luv:
        return
    luv = ["wine", args.luv] if args.wine else [args.luv]
    failures, counts = check(manual, args.manual, luv, args.out)
    for f in failures:
        print(f)
    summary = f"{counts['run']} examples run, {counts['errors']} error examples"
    if counts["skipped"]:
        summary += f", {counts['skipped']} examples not run (luv il)"
    print(f"makedoc: {summary}" + (f", {len(failures)} failed" if failures else ""))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
