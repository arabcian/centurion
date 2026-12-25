#!/usr/bin/env python3
"""Health → Console shows every program the GUI starts: each QProcess must be handed to consolelog::watch on the
line right after it is created (before the caller's own slots), and each startDetached must be logged with
consolelog::detached. Run: python3 gui/tests/console_watch_static_test.py
"""
from pathlib import Path
import re
import sys

SRC = Path(__file__).resolve().parents[1] / "src"
CREATE = re.compile(r'(?:\b(\w+)\s*=\s*new QProcess\b|^\s*QProcess\s+(\w+)\s*;)')
failures = []
created = detached = 0
for path in sorted(SRC.glob("*.cpp")):
    lines = path.read_text().split("\n")
    for i, line in enumerate(lines):
        m = CREATE.search(line)
        if m:
            name = m.group(1) or m.group(2)
            nxt = lines[i + 1] if i + 1 < len(lines) else ""
            if re.search(r'\bstartDetached\(', "\n".join(lines[i:i + 12])):
                continue  # a QProcess only used to start a detached program: checked below
            created += 1
            target = name if m.group(1) else "&" + name
            if not re.match(r'\s*consolelog::watch\(' + re.escape(target) + r'\b', nxt):
                failures.append(f"{path.name}:{i + 1}: {name} is not followed by consolelog::watch({target}…)")
        if re.search(r'\bstartDetached\(', line) and not line.lstrip().startswith("//"):
            detached += 1
            if "consolelog::detached(" not in lines[i - 1]:
                failures.append(f"{path.name}:{i + 1}: startDetached without consolelog::detached on the line before")

# QProcess members declared in a header: the class's .cpp watches them before its first connect to them.
MEMBER = re.compile(r'^\s*QProcess\s*(\*\s*const\s+)?(\w+)\s*(=\s*new QProcess\b[^;]*)?;', re.M)
for header in sorted(SRC.glob("*.h")):
    for m in MEMBER.finditer(header.read_text()):
        if m.group(1) and not m.group(3):
            continue  # a pointer without its own process
        name = m.group(2)
        target = name if m.group(1) else "&" + name
        cpp = header.with_suffix(".cpp")
        text = cpp.read_text() if cpp.exists() else ""
        created += 1
        watch = re.search(r"consolelog::watch\(" + re.escape(target) + r"[,)]", text)
        watched = watch.start() if watch else -1
        first_use = min([i for i in (text.find(f"connect({target},"), text.find(f"{name}.start("), text.find(f"{name}->start(")) if i >= 0] or [len(text)])
        if watched < 0 or watched > first_use:
            failures.append(f"{header.name}: member {name} is not passed to consolelog::watch({target}) before it is used")

# A tool must not stay in the GUI's session, or it could use the PIN grant (childsession.h). watch() installs that;
# a modifier of the caller's own replaces it, so it has to call setsid() itself.
if "childsession::install(p);" not in (SRC / "consolelog.cpp").read_text():
    failures.append("consolelog.cpp: watch() does not install the session of its own")
for path in sorted([*SRC.glob("*.cpp"), *SRC.glob("*.h"), *SRC.glob("*.inc")]):
    if path.name == "childsession.h":
        continue
    for i, line in enumerate(path.read_text().split("\n")):
        if re.search(r'\b(setChildProcessModifier|setUnixProcessParameters)\(', line) and "::setsid();" not in line:
            failures.append(f"{path.name}:{i + 1}: a child process modifier without ::setsid()")

main = (SRC / "main.cpp").read_text()
if "consolelog::installMessageHandler();" not in main:
    failures.append("main.cpp: the Qt message handler is not installed")
health = (SRC / "healthtab.cpp").read_text()
if 'addPage(advanced, new LazyWidget([] { return new ConsolePage; }), tr("Console"), QStringLiteral("console"));' not in health:
    failures.append("healthtab.cpp: Console is not an Advanced page")

for f in failures:
    print("FAIL", f)
print(f"{created} QProcess creations, {detached} detached starts checked")
sys.exit(1 if failures or created < 40 else 0)
