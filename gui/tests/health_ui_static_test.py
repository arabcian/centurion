#!/usr/bin/env python3
"""Dependency-free source/config and historical-log contract checks for the Health UI.

These checks complement, but never replace, a real Qt6 build and GUI smoke test.
Run: python3 gui/tests/health_ui_static_test.py
"""
from pathlib import Path

from sourcebody import whole

SRC = Path(__file__).resolve().parents[1] / "src"
health = whole(SRC / "healthtab.cpp")
header = (SRC / "healthtab.h").read_text()
overview = (SRC / "overviewpage.cpp").read_text()
cards = (SRC / "overviewcards.cpp").read_text()
smart = (SRC / "smartpage.cpp").read_text()
sources = (SRC / "diagsources.cpp").read_text()

checks = {
    "single-level Health stack": 'pages_ = new QStackedWidget' in health and 'sub_->' not in health,
    "searchable primary navigation": 'healthNavSearch' in health and 'navigation_->setCurrentItem' in health,
    "searchable system tool catalog": 'healthToolSearch' in health and 'toolPages_ = new QStackedWidget' in health,
    "original lazy system tools reused": 'systools::addPages(&toolsRegistry)' in health,
    "overview deep links preserved": 'OverviewPage::openPage' in health and 'showPage(page)' in health,
    "SMART remains accessible directly": 'addPage(hardware, smartTool' in health,
    "event/search filters": 'severityFilter_->addItem' in health and 'eventSearch_->setClearButtonEnabled' in health,
    "simple and technical event views": 'friendlyEvent(' in health and 'technicalEvents_' in header,
    "older saved event days": 'savedLog(diagsrc::SavedLog::Health, MAX_ROWS, LOG_MAX_BYTES, day)' in health and '[self, day = dayFilter_]' in health and 'path + QStringLiteral(".1")' in sources,
    "archived rows excluded from live DBus events": 'for (const auto &event : sessionEvents_)' in health and health.count('sessionEvents_.append(') == 1 and 'list_->' not in health.split('HealthTab::eventsSince(', 1)[1].split('return out;', 1)[0],
    "ungrouped event stream bounded": 'sessionEvents_.size() > 5000' in health and health.index('sessionEvents_.append(') < health.index('addEvent(e, bootId);'),
    "read errors visible in simple view": 'scanWarning_->setVisible(!warning.isEmpty())' in health,
    "user acknowledgment does not delete logs": 'void HealthTab::markSeen()' in health and 'guiSettings().setValue(QStringLiteral("health/seen_ms")' in health,
    "no invented hardware health verdict": 'Only logged and available indicators are assessed' in overview,
    "dashboard priority sorting": 'std::stable_sort(sorted.begin(), sorted.end()' in overview,
    "recommendations lead to actual pages": 'Q_EMIT openPage(recommendedTarget_)' in overview,
    "responsive overview": 'width >= 760 ? 2 : 1' in overview and 'around ? 5 : wide >= 760 ? 4 : wide >= 440 ? 2 : 1' in (SRC / "healthboard.h").read_text(),
    "drive health summary and advanced table": 'detailsButton_->setCheckable(true)' in smart and 'cardsLayout_->addWidget(card)' in smart,
    "unknown drives not called healthy": 'insufficient ? tr("Not checked")' in smart,
    "tool groups do not depend on translated tab text": 'label == QLatin1String' not in health and 'property("toolKey")' in health,
    "drive health card on the overview": '{"disk", QT_TRANSLATE_NOOP("OverviewPage", "Drive Health"), "smart"' in cards,
    "sleep card has no rate without a measured sleep": '!perHour.isDouble()' in cards.split('sleepBody(', 1)[1].split('\n}\n', 1)[0],
    "install hint is not Gentoo-only": 'emerge' not in smart,
    "navigation group headings use the accent in Studio": 'theme::experimentalEnabled() ? theme::ACCENT : theme::MUTED' in health,
}

checks['archive uses the bounded shared parser'] = 'out.files = scanSavedLog(source, maxBytesPerFile' in sources and 'auto line = parseLine(record)' in sources

for name, ok in checks.items():
    print(('PASS' if ok else 'FAIL') + ' - ' + name)
assert all(checks.values()), 'At least one static Health UI check failed.'
print(f'PASS: {len(checks)} static checks')
