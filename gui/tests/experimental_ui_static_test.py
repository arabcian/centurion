#!/usr/bin/env python3
"""Guardrails for Experimental UI integration when Qt development files are unavailable.

Static checks do not replace a compile or a real hardware regression run.
"""
from pathlib import Path
import re
from sourcebody import whole

ROOT = Path(__file__).resolve().parents[2]
def source(path):
    return whole(ROOT / path)

def check(title, condition):
    if not condition:
        raise AssertionError(title)
    print('PASS', title)

main = source('gui/src/mainwindow.cpp')
nav = source('gui/src/uinavigator.cpp')
theme = source('gui/src/theme.cpp')
home = source('gui/src/hometab.cpp')
optimize = source('gui/src/optimizetab.cpp')
studio_views = source('gui/src/optimizeviews.cpp')
studio_list = studio_views[studio_views.index('Page::Listing Page::searched('):studio_views.index('bool Page::reveal(')]
studio_reveal = studio_views[studio_views.index('bool Page::reveal('):].split('\n}\n', 1)[0]
cmake = source('gui/CMakeLists.txt')
check('all original top-level pages remain constructed', all(
    x in main for x in ['new HomeTab', 'new FwattrTab', 'new RyzenTab', 'new IntelTab',
                     'new NvidiaTab', 'new AmdGpuTab', 'new OptimizeTab',
                     'new LightingTab', 'new Zone4Tab', 'new HealthTab', 'new ScenesTab']))
check('original conditional hardware availability preserved', all(
    x in main for x in ['FwattrTab::present()', 'NvidiaTab::present()',
                     'AmdGpuTab::present()', 'lighting::present()',
                     'lighting::zone4Present()', 'sysinfo::isIntel()']))
check('all original operational connections preserved', all(
    x in main for x in ['HealthTab::levelChanged', 'HealthTab::openTab',
                     'HomeTab::dgpuRestored', 'setFanControls',
                     'SceneEngine::finished', 'TrialBar', 'DriftWatch',
                     'SmartWatch', 'LidWatch']))
check('drawing choice saves via Qt settings, one layout only', all(
    x in theme for x in ['CENTURION_GRAPHICS', 'ui/graphics', 'saveRichGraphics']) and 'ui/mode' not in theme)
check('feature-preserving reorder relies on tab IDs, not recreating content', all(
    x in main for x in ['tabData(i)', 'moveTab(from, target)', 'arrangeTabs()', 'rebuildExperimentalNavigation()']))
check('Health and Home deep links follow canonical page IDs', all(
    x in main for x in ['tabs_->tabBar()->tabData(i).toString() == label',
                     'HomeTab::openPageRequested']))
check('late dGPU discovery still inserts its tab', all(
    x in main for x in ['ensureNvidiaTab()', 'tabs_->insertTab(at, nvidia_',
                     'Q_EMIT nvidiaTabAdded()']))
check('new navigator only changes navigation state', all(
    x in nav for x in ['setCurrentIndex', 'openNavigationTarget', 'ensureWidgetVisible'])
    and not re.search(r'privileged::|QProcess|applyProfile|setFanTarget|run\(', nav))
check('navigator indexes sub-tabs without activating lazy pages during search', all(
    x in nav for x in ['findChildren<QTabWidget *>', 'inner->tabText(j)',
                     'navigationEntries()', 'isVisibleTo(page)']))
check('Home route is wired to canonical main-tab navigation',
    '&HomeTab::openPageRequested' in main and 'void MainWindow::showTab' in main)
check('experimental style uses current Centurion theme tokens', all(
    x in theme for x in ['/* Experimental: three depths', 'QTabWidget#expPageStack',
                       'QGroupBox', '@BG0', '@ACCENT']))
check('Optimize searches real setting rows without applying them', all(
    x in studio_list for x in ['tab_->rows_', 'knobcatalog::rank(', 'list_->arrange(order)'])
    and all(x in studio_reveal for x in ['list_->ensureWidgetVisible(w', 'editor->setFocus()'])
    and not any(x in studio_list + studio_reveal for x in ['write(', 'runOp', 'applySelected', 'act()']))
check('CMake builds new navigator source', 'src/uinavigator.cpp' in cmake)
check('original helper source stays external to UI edits',
    'src/privileged.cpp' in cmake and 'src/uinavigator.cpp' in cmake)
check('no duplicated main-window implementation', main.count('void MainWindow::arrangeTabs()') == 1)
print('PASS: 15 Experimental UI source checks')
