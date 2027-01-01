#!/usr/bin/env python3
"""Dependency-free contracts for the Centurion Health / System Tools directory.

Static source checks only; NOT a Qt compilation or visual rendering test.
Run: python3 gui/tests/health_catalog_redesign_static_test.py
"""
from pathlib import Path

from sourcebody import whole

src = Path(__file__).resolve().parents[1] / 'src'
health = whole(src / 'healthtab.cpp')
header = (src / 'healthtab.h').read_text()
overview = (src / 'overviewpage.cpp').read_text()
triage = (src / 'advanceddiagnostics.cpp').read_text()


def has_all(*phrases):
    return all(p in health for p in phrases)


catalog = health.split('void HealthTab::rebuildToolCatalog() {', 1)[1].split('\nbool HealthTab::eventFilter(', 1)[0]
card = health.split('QWidget *HealthTab::toolButton(', 1)[1].split('\nvoid HealthTab::rebuildToolCatalog()', 1)[0]

checks = {
    'search and page title still available': has_all('healthDirectoryTitle', 'healthToolSearch', 'Search by symptom, device or code'),
    'status counters, tiles and note removed from System Tools': all(x not in catalog for x in ('healthStatusTile', 'overview_->cards()', 'statusNote', 'Needs attention', 'Not checked')),
    'symptoms are routed only from System Overview': 'Diagnose a symptom…' in overview and 'Q_EMIT triage(key)' in overview and 'healthSymptomTile' not in health and 'diagnostics_->startTriage(category)' in health,
    'all six H18 category keys still valid': all(f'QStringLiteral("{x}")' in triage for x in ('gpu', 'storage', 'radio', 'sleep', 'cpu', 'crash')),
    'directory cards remain interactive and readable': has_all('class DiagnosticEntryCard final : public QFrame', 'new DiagnosticEntryCard', 'mouseReleaseEvent(QMouseEvent *event)', 'keyPressEvent(QKeyEvent *event)', 'Qt::Key_Return', 'Qt::Key_Space'),
    'favorites are the exclusive source of the Favorites cards': all(x in catalog for x in ('const auto pins = toolList(QStringLiteral("health/pinned_tools"));', 'const auto favorites = byKeys(pins);')),
    'Favorites is left out when empty, not filled with random default cards': all(x in catalog for x in ('if (!favorites.isEmpty())', 'v->addWidget(heading(tr("Favorites")')) and 'recommendedKeys' not in catalog,
    'quick access no hardcoded EDID/firmware/power defaults': all(k not in catalog for k in ('QStringLiteral("EDID / VRR")', 'QStringLiteral("Power Limit Source Map")', 'QStringLiteral("Hardware snapshot")')),
    'favorite cards honor available width': 'std::min(toolFeaturedColumns_, int(favorites.size()))' in catalog and 'width / 390, 1, 3' in catalog,
    'cards let text grow instead of clipping': 'setMaximumHeight' not in card and 'new DiagnosticEntryCard' in card and 'auto *description = new QLabel(about)' in card,
    'pinning does not open the underlying tool': has_all('healthCatalogPin', 'guiSettings().setValue(QStringLiteral("health/pinned_tools")', 'card->setActivation([this, page] { openTool(page); })'),
    'tool opening still uses lazy original page': has_all('toolPages_->setCurrentWidget(page)', 'systools::addPages(&toolsRegistry)'),
    'filtered directory remains two column': has_all('width / 480, 1, 2', 'healthCatalogSection', 'healthToolCategory'),
    'real tool safety badges and filters preserved': has_all('toolcatalog::badges(info.flags)', 'toolFilter_ == QLatin1String("changes")', 'toolFilter_ == QLatin1String("safe")'),
    'areas, recent items and pins remain filterable': has_all('healthToolAreaFilter', 'health/recent_tools', 'health/pinned_tools'),
    'collapse groups use stable area IDs and are never persisted': has_all('static_cast<int>(area)') and 'catalog_collapsed_groups' not in health,
    'catalog swaps do not delete a clicked widget immediately': has_all('takeWidget()', 'old->deleteLater()'),
    'Health navigation still links to System Tools': 'Browse System Tools' in overview and 'openPage(QStringLiteral("tools"))' in overview,
    'shortcut does not override global Ctrl+K': 'Qt::CTRL | Qt::SHIFT | Qt::Key_F' in health,
    'no eager background tool execution': 'toolPages_->setCurrentWidget(page)' in health,
}

for name, passed in checks.items():
    print(('PASS' if passed else 'FAIL') + ': ' + name)
assert all(checks.values())
print(f'PASS: {len(checks)} Health / System Tools UI contracts')
