#!/usr/bin/env python3
"""Cross-page source checks only: Qt compilation and device interaction remain mandatory."""
from pathlib import Path
from sourcebody import whole
ROOT = Path(__file__).resolve().parents[2] / 'gui' / 'src'
read = lambda f: whole(ROOT / f)
main, health, intel, scenes = [read(f) for f in ('mainwindow.cpp', 'healthtab.cpp', 'inteltab.cpp', 'scenestab.cpp')]
fw, ryzen, nvidia, home, optimize, amd, lighting, ui = [read(f) for f in ('fwattrtab.cpp', 'ryzentab.cpp', 'nvidiatab.cpp', 'hometab.cpp', 'optimizetab.cpp', 'amdgputab.cpp', 'lightingtab.cpp', 'experimentalui.h')]
checks = {
    'Main menu uses canonical hardware-gated tabs, not duplicated panels': 'tabs_->indexOf(page)' in main and 'rebuildExperimentalNavigation()' in main,
    'Pages stand in a top bar that gives up its words in a narrow window': 'expBar_->setNavigation(' in main and 'navWidth()' in read('shell.cpp') and 'level <= 6' in read('shell.cpp'),
    'Health keeps one searchable section list in both modes': 'split->addWidget(rail);' in health and 'healthPagePicker' not in health,
    'Health deep links select through the navigation tree': 'navigation_->setCurrentItem(item)' in health,
    'System tools keep original toolPages, without a second tree': 'toolNavigation_' not in health and 'toolPages_->addWidget(page)' in health,
    'Intel has two task workspaces': all(x in intel for x in ['Voltage, safety && startup','Limits && throttling','root->addWidget(work, 1)']) and 'Startup && daemon' not in intel,
    'Intel Classic retains original scrolling form': 'mid->addLayout(left, 1)' in intel and 'mid->addLayout(right, 1)' in intel,
    'Firmware groups stand in equal wings (Classic: full width), no duplicate': 'board = new limitui::LimitBoard(card);' in fw and 'pl->addWidget(box);' in fw and 'studioGrid' not in fw and 'rows_.append({a, slider, spin, apply, def, baselineNote})' in fw,
    'Unavailable WMI baseline replaces the controls in the existing row': all(t in fw for t in [
        'g->addWidget(baselineNote, r, 1)', 'r.baselineNote->setVisible(!note.isEmpty())',
        'r.spin->setSpecialValueText(', 'r.slider->setVisible(note.isEmpty())',
        'connect(rescan_, &QPushButton::clicked, this, &FwattrTab::rebuild)']),
    'Firmware still locks non-Custom profile': 'refreshLockState()' in fw and 'setBusy(busy_)' in fw,
    'Scenes automation is visible under the editor, one real box': scenes.count('autoBox = new QGroupBox') == 1 and 'body->addWidget(new ActionBar(new FoldRow({auto_, strip({muted(tr("On AC")), onAc_' in scenes and 'right->addWidget(autoBox)' in scenes,
    'Home original controls and EC plot': 'homeWorkspace' in home and 'temperaturePlot_->append(cpu, gpu)' in home,
    'Ryzen original slot widgets and diagnostics': 'slots_.append({ccd, s, e, d, id, cppc, mhz, volt, watt})' in ryzen and 'ACTIVITY LOG' in ryzen,
    'NVIDIA real curve editor and on-demand logs': 'vf_ = new VfCurveWidget' in nvidia and 'ACTIVITY LOG' in nvidia,
    'Optimize real autotune parameters and settings search': 'autoGoal_' in optimize and 'tab_->autoGoal_' in read('optimizeviews.cpp') and '&QLineEdit::textChanged' in read('optimizestudio.cpp') and 'listRows(false)' in read('optimizestudio.cpp'),
    'AMD GPU dynamic firmware controls preserved': 'cards_ = cards()' in amd and 'rebuildForm()' in amd,
    'Lighting physical keyboard and effect editor': 'new KeyboardView' in lighting and 'new Flanks(LightingPages::side(fxBox, memory), kbBox, LightingPages::side(settings, dev)' in lighting,
    'Disclosure spans the row': 'setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed)' in ui,
    'Studio tab captions escape the ampersand': all(t in intel for t in ['tr("Voltage, safety && startup")', 'tr("Limits && throttling")']) and 'tr("Hardware && Firmware")' in home,
    'Home has no duplicate metric strip': 'expCpuValue_' not in home and 'experimentalui::strip' not in home,
    'Stability tests are separate framed runs': all('new QGroupBox(tr("%s"))' % t in (ROOT / f).read_text() for f, t in [('cpustressbox.cpp', 'CPU Test'), ('memtestbox.cpp', 'Memory Test'), ('gpustressbox.cpp', 'GPU Test')]),
    'Home puts equal cards on top, then the tiles, then the device card': all(t in home for t in [
        'cells->addWidget(top[i], row, i * 6 / int(top.size()), 1, 6 / int(top.size()))', 'cells->addWidget(liveSensors, row++, 0, 1, 6)',
        'detailTabs->addTab(dev, tr("Device"))', 'detailTabs->addTab(hardware, tr("Hardware && Firmware"))',
        '{QStringLiteral("devices"),detailCard}']) and 'QSplitter' not in home,
    'Disclosure does not apply any setting': 'QToolButton *disclosure' in ui and 'panel->setVisible(on)' in ui and 'QProcess' not in ui,
}
for label, result in checks.items():
    if not result: raise AssertionError(label)
    print('PASS', label)
print('PASS:',len(checks),'Studio composition checks (not a binary test)')
