"""Generates the forwarding members of the Direct2D window-target proxy from the SDK's d2d1.h:
every pure virtual of ID2D1Resource and ID2D1RenderTarget, its parameter list verbatim, calling
the real target.
usage: gen_stand_in.py <d2d1.h> <out.inc>"""

import re
import sys

if sys.argv[1:2] in (["-h"], ["--help"]):
    print(__doc__)
    sys.exit(0)

header = open(sys.argv[1], encoding="utf-8", errors="replace").read()


def block(interface: str) -> str:
    start = header.index(f") {interface}  :")
    open_brace = header.index("{", start)
    depth = 0
    for index in range(open_brace, len(header)):
        if header[index] == "{":
            depth += 1
        elif header[index] == "}":
            depth -= 1
            if depth == 0:
                return header[open_brace + 1 : index]
    raise ValueError(interface)


def split_params(text: str) -> list[str]:
    params: list[str]
    params, depth, current = [], 0, ""
    for char in text:
        if char == "(":
            depth += 1
        elif char == ")":
            depth -= 1
        if char == "," and depth == 0:
            params.append(current)
            current = ""
        else:
            current += char
    if current.strip():
        params.append(current)
    return [p.strip() for p in params]


method = re.compile(
    r"STDMETHOD(?:_\(\s*([^,]+?)\s*,\s*(\w+)\s*\)|\(\s*(\w+)\s*\))\s*\((.*?)\)\s*(CONST)?\s*PURE\s*;",
    re.S,
)
out: list[str] = []
names: list[str] = []
for interface in ("ID2D1Resource", "ID2D1RenderTarget"):
    body = block(interface)
    for match in method.finditer(body):
        returns = match.group(1) or "HRESULT"
        name = match.group(2) or match.group(3)
        params_text = " ".join(match.group(4).split())
        params_text = re.sub(r"=\s*NULL\b", "= nullptr", params_text)  # this project: nullptr
        constness = " const" if match.group(5) else ""
        params = split_params(params_text)
        if params == ["void"] or params == []:
            params = []
        arg_names = []
        for param in params:
            # The name: the last identifier once SAL annotations (which may hold commas and
            # ">=") and a default value are gone.
            plain = re.sub(r"\b_\w+_\s*\([^()]*\)", " ", param)
            plain = re.split(r"\s=\s", plain)[0]
            tokens = re.findall(r"[A-Za-z_]\w*", plain)
            arg_names.append(tokens[-1])
        call = f"real_->{name}({', '.join(arg_names)})"
        result = "" if returns == "void" else "return "
        out.append(
            f"  {returns} STDMETHODCALLTYPE {name}({', '.join(params)}){constness}"
            f" noexcept override {{ {result}{call}; }}"
        )
        names.append(name)
open(sys.argv[2], "w", encoding="utf-8", newline="\n").write(
    "// Generated from the SDK's d2d1.h (ID2D1Resource, ID2D1RenderTarget): each pure virtual\n"
    "// forwarded to the real target. Regenerate rather than edit.\n" + "\n".join(out) + "\n"
)
print(len(names), "methods:", " ".join(names))
