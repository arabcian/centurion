#!/usr/bin/env python3
"""Source contracts only; native tests and GUI integration remain required."""
import unittest
from pathlib import Path
from sourcebody import whole
R = Path(__file__).resolve().parents[1] / 'src'
S = whole(R / 'optimizetab.cpp')
class Stage1(unittest.TestCase):
    def test_previews_precede_writes(self):
        boot = S.split('void OptimizeTab::setBoot(',1)[1].split('void OptimizeTab::clearBoot(',1)[0]
        self.assertLess(boot.index('optimizestudio::Page::ask('), boot.index('runOp('))
        apply = S.split('void OptimizeTab::applySelected(',1)[1]
        self.assertLess(apply.index('preview.exec()'), apply.index('applyValues('))
    def test_firmware_query_async(self):
        section = (R/'systools.cpp').read_text().split('struct FirmwareUpdate {',1)[1].split('QWidget *actionBar(',1)[0]
        self.assertNotIn('list.waitForFinished', section)
        self.assertIn('QProgressDialog::canceled', section)
        self.assertIn('Remaining updates were not started.', section)
    def test_window_and_splitter_preferences(self):
        self.assertIn('restoreGeometry(windowSettings.value', (R/'mainwindow.cpp').read_text())
        self.assertIn('split->restoreState', (R/'cosearchdialog.cpp').read_text())
if __name__ == '__main__': unittest.main()
