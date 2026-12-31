"""For the source checks: the body of one function, wherever it stands in its file (C++ and Rust), and a file with its parts."""
import re

_SKIP = re.compile(r'''//[^\n]*|/\*.*?\*/|r(\#*)".*?"\1|R"([^(\s]*)\(.*?\)\2"|"(?:\\.|[^"\\])*"|'(?:\\[^']+|[^'\\\n])\'''', re.S)


def body(source, signature):
    """From `signature` to the brace that closes its block. A declaration (`;` before the block) is passed over."""
    start = source.find(signature)
    while start >= 0:
        depth, brackets, i = 0, 0, start
        while i < len(source):
            skipped = _SKIP.match(source, i)
            if skipped:
                i = skipped.end()
                continue
            c = source[i]
            if c in '([':
                brackets += 1
            elif c in ')]':
                brackets -= 1
            elif c == ';' and not depth and brackets <= 0:
                break
            elif c == '{' and (depth or brackets <= 0):
                depth += 1
            elif c == '}' and depth:
                depth -= 1
                if not depth:
                    return source[start:i + 1]
            i += 1
        start = source.find(signature, start + 1)
    raise AssertionError(f'no function body for {signature!r}')


def whole(path):
    """The text of a source file and of the parts that were split off from it (name_*.cpp next to name.cpp)."""
    return ''.join(p.read_text() for p in [path, *sorted(path.parent.glob(path.stem + '_*' + path.suffix))])
