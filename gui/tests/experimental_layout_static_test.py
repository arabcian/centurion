#!/usr/bin/env python3
"""Source-only regression guards, NOT a substitute for Qt compilation or device QA."""
from pathlib import Path
from sourcebody import whole
ROOT = Path(__file__).resolve().parents[2]
BASE = ROOT / 'gui/src'
read = lambda name: whole(BASE / name)
files = {n: read(n) for n in ('hometab.cpp', 'ryzentab.cpp', 'nvidiatab.cpp',
        'optimizetab.cpp', 'overviewpage.cpp', 'healthtab.cpp', 'scenestab.cpp',
        'lightingtab.cpp', 'fwattrtab.cpp', 'experimentalui.h', 'theme.cpp', 'ryzenadvanced.cpp')}
def ordered(source, *markers):
    positions = [source.find(marker) for marker in markers]
    return all(pos >= 0 for pos in positions) and all(a < b for a, b in zip(positions, positions[1:]))

checks = {
 'Home actually builds real 2-column workspace': 'homeWorkspace' in files['hometab.cpp'] and 'temperaturePlot_->append(cpu, gpu)' in files['hometab.cpp'],
 'Home never introduces NVML polling': 'nvidia-smi' not in files['experimentalui.h'] and 'NVML' not in files['experimentalui.h'],
 'Home Classic order and shared adaptive grid retained': all(t in files['hometab.cpp'] for t in ['home/classicPanelOrder', 'cells->addWidget(visible[i], i / columns, i % columns', '{QStringLiteral("hardware"),hardware},{QStringLiteral("monitoring"),liveSensors}']),
 'Ryzen existing SMU slot layout retained': 'slots_.append({ccd, s, e, d, id, cppc, mhz, volt, watt})' in files['ryzentab.cpp'],
 'Ryzen single authoritative CCD slot editor': 'coreGrid_ = gridHost' in files['ryzentab.cpp'] and 'root->addWidget(coreBox, experimental ? 0 : 1)' in files['ryzentab.cpp'],
 'Ryzen labels use offset units, not misleading millivolts': 'Curve Optimizer offset for this slot' in files['ryzentab.cpp'] and ' mV' not in files['ryzentab.cpp'],
 'Ryzen tuning tabs precede monitoring tabs': ordered(files['ryzentab.cpp'], 'tabs->addTab(curveScroll, tr("Curve Optimizer"))', 'new RyzenAdvanced(tabs,', 'tabs->addTab(smu, tr("SMU Telemetry"))', 'tabs->addTab(raw, tr("Raw PM Table"))') and ordered(files['ryzenadvanced.cpp'], 'tabs_->addTab(curves_, tr("Curve Shaper / iGPU"))', 'tabs_->addTab(limits_, merged_ ? tr("Curve Shaper / PBO") : tr("PBO / DPTC"))'),
 'Ryzen readings stand over every page': 'readings_ = new PagesHeader(tabs)' in files['ryzentab.cpp'] and 'strip->addWidget(tiles)' in files['ryzentab.cpp'],
 'NVIDIA uses original full-width VfCurveWidget': 'root->addWidget(curve, 1)' in files['nvidiatab.cpp'] and 'vf_ = new VfCurveWidget' in files['nvidiatab.cpp'],
 'NVIDIA original write/reset operations retained': all(t in files['nvidiatab.cpp'] for t in ['applyOffsets', 'reset_all', 'resetAll', 'toggleDefault']),
 'Optimize autotune parameters preserved': all(t in files['optimizetab.cpp'] for t in ['autoGoal_', 'autoCtx_', 'weightsBtn', 'calBtn', 'applySelected']),
 'Health reports from real overview helper': 'userhelper::run(req' in files['overviewpage.cpp'] and 'rebuildCards(cards)' in files['overviewpage.cpp'],
 'Health actions have actual destinations': all(t in files['healthtab.cpp'] for t in ['"smart"', '"tools"', '"klog"', 'showPage(page)']),
 'Scenes dynamic editor preserved': 'saveCurrent()' in files['scenestab.cpp'],
 'Lighting physical keyboard retained': 'new KeyboardView' in files['lightingtab.cpp'] and 'new Flanks(LightingPages::side(fxBox, memory), kbBox, LightingPages::side(settings, dev)' in files['lightingtab.cpp'],
 'Firmware discovery and safety checks retained': all(t in files['fwattrtab.cpp'] for t in ['FwattrTab::discover()', 'refreshLockState()', 'applyAll()', 'readOnlyAttr']),
 'Studio design tokens and task layouts present': all(t in files['theme.cpp'] for t in ['QWidget#expShell', 'QToolButton#expDisclosure', 'QTabWidget#expPageStack']) and all(t in (files['hometab.cpp'] + files['scenestab.cpp'] + files['lightingtab.cpp']) for t in ['homeWorkspace','scenesWorkspace','lightingWorkspace']),
 'Original callbacks unchanged for operations': all(t in files['hometab.cpp'] for t in ['&HomeTab::refreshLive', 'applyProfile(', 'setFanTarget(']),
 'Health overview uses one full-width column order in both modes': 'outer->addWidget(buildVerdict(more));' in files['overviewpage.cpp'] and 'healthWorkspace' not in files['overviewpage.cpp'],
 'Optimize lends its controls to the Studio page by name': 'studio_ = new optimizestudio::Page(this, groups_, {calBtn, inspectMenu, fieldBtn, weightsBtn, back_, forward_});' in files['optimizetab.cpp'],
}
for key, ok in checks.items():
    if not ok: raise AssertionError(key)
    print('PASS', key)
print('PASS:', len(checks), 'layout source checks')
