#!/usr/bin/env python3
"""Source-only regression contracts for the user-requested Tour 29 changes."""
from pathlib import Path
from sourcebody import whole
root=Path(__file__).resolve().parents[2]
def read(p): return (root/p).read_text()
def gui(p): return whole(root/'gui/src'/p)
assert '#include "sysinfo.h"' in gui('hometab.h')
assert 'PresentationReading' in gui('sysinfo.h')
assert 'new shell::TopBar' in gui('mainwindow.cpp') and 'minimumSizeHint() const override { return {480, HEIGHT}; }' in gui('shell.h')
assert 'tr("Diagnose a symptom…")' in gui('overviewpage.cpp') and 'advanceddiagnostics::triageCategories()' in gui('overviewpage.cpp')
assert 'healthSymptomTile' not in gui('healthtab.cpp') and 'Guided triage: start here' in gui('advancedhealth.cpp')
assert 'qualityTable' in gui('calibrationdatadialog.cpp') and 'profilediff::display(receipt)' in gui('optimizetab.cpp')
assert 'scenes::sceneObject' in gui('scenestab.cpp') and 'Firmware limits' in gui('profilediff.h')
assert 'x.isUndefined()' in gui('profilediff.h') and 'y.isUndefined()' in gui('profilediff.h')
assert 'show all events'.lower() in gui('scenestab.cpp').lower() and 'groups.value(e.id' in gui('scenestab.cpp')
assert 'tuneoutcome::scene(' in gui('scenes.cpp')
assert 'tunerefusal::sentence(' in gui('tuneoutcome.h') and 'mismatch_count' in gui('tunerefusal.h') and 'readback_missing' in gui('tunerefusal.h')
assert 'scenes::activeScene() == name' in gui('scenestab.cpp') and '? theme::OK' in gui('scenestab.cpp')
assert 'captured_ = entries;' in gui('kernelparamspage.cpp') and 'QSaveFile f(path)' in gui('kernelparamspage.cpp')
assert '"entries", captured_' in gui('kernelparamspage.cpp') and 'value_limit_bytes' in gui('kernelparamspage.cpp')
assert 'op == "ksnap" ? 80 * 1024 * 1024 : 4 * 1024 * 1024' in gui('privileged.cpp')
assert 'refreshDebugfs' in gui('optimizetab.cpp') and 'debugfsRefreshing_' in gui('optimizetab.cpp')
rust=read('crates/centurion-helpers/src/nvreg.rs')
assert '"-p", module' in rust and 'crate::trusted_path' in rust and 'validate_dynamic' in rust
assert 'let catalog = discover();' in rust and 'file unchanged' in rust
assert 'iommu.strict=0' in gui('bootadvisor.cpp') and 'cpuhp.parallel=0' in gui('bootadvisor.cpp')
# The words of tune-helper are quoted to the user, never compared: codes and fields decide (tunerefusal.h).
import re
helper=read('crates/centurion-helpers/src/bin/tune-helper.rs')+read('crates/centurion-helpers/src/tune.rs')+read('crates/centurion-helpers/src/autotune.rs')
said={x for x in re.findall(r'"((?:[^"\\\n]|\\.)*)"', helper) if ' ' in x and '{' not in x}
# By name pattern, so that a file split off from one of these is checked too.
names=sorted({p.name for pattern in ('optimize*','autotune*','calibration*','tun*','tray*','presetapprovals*','scene*') for p in (root/'gui/src').glob(pattern)})
assert {'optimizetab.cpp','optimizestudio.cpp','optimizeviews.cpp','tuneissues.h','tunerefusal.h','tuneoutcome.h','tunehistory.h','tuneplan.h','tray.cpp','presetapprovals.cpp','scenes.cpp'} <= set(names)
for name in names:
    for m in re.finditer(r'(?:[=!]=\s*|(?:contains|startsWith|endsWith|indexOf|compare)\(\s*)(?:QLatin1String\(|QStringLiteral\()?"((?:[^"\\]|\\.)*)"', read('gui/src/'+name)):
        text=m.group(1)
        if text in ('More performance', 'Leaner memory'): continue  # names of a proposal's balances, no reasons
        if (name, text) == ('scenestab.cpp', 'Set the '): continue  # the wording of a firmware attribute, not of the helper
        assert not (re.search(r'\w\w \w\w', text) and any(x.startswith(text) for x in said)), f'{name} compares a text of the helper: {text!r}'
print('PASS: Tour 29 user-request source contracts (not Qt/Rust behavior tests)')
