#!/usr/bin/env python3
"""The operations that need the password every time are the same in the GUI and in the helper.

sysadmin::helperFor() (C++) and CONFIG_OPS (Rust) each hold the list. An operation missing in one of them is
sent to a helper that refuses it."""
from pathlib import Path
import re

root = Path(__file__).resolve().parents[2]
gui = (root / 'gui/src/sysadmin.cpp').read_text()
rust = (root / 'crates/centurion-helpers/src/sysadmin.rs').read_text()
names = lambda text: re.findall(r'"(\w+)"', text)
sent = names(re.search(r'QStringList configOps\{(.*?)\};', gui, re.S)[1])
served = names(re.search(r'CONFIG_OPS: &\[&str\] = &\[(.*?)\];', rust, re.S)[1])
# A Testing trial is not started through helperFor(): it names the helper itself.
trial = (root / 'gui/src/testingexperiment.cpp').read_text()
assert 'helperPath(QStringLiteral("sysadmin-config-helper")), write_' in trial
assert len(sent) == len(set(sent)) and len(served) == len(set(served))
assert set(sent) | {'testing_write'} == set(served), (sent, served)
print(f'{len(served)} configuration operations checked')
