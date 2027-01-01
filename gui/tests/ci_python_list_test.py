#!/usr/bin/env python3
"""Every Python test script runs in CI: one `- run: python3 <script>` line each, the form scripts/ci-local.sh reads too."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class CiPythonListTest(unittest.TestCase):
    def test_every_script_is_listed_once(self):
        workflow = (ROOT / '.github/workflows/ci.yml').read_text()
        listed = re.findall(r'^ *- run: python3 ([^ ]+\.py)$', workflow, re.M)
        scripts = [str(p.relative_to(ROOT)) for folder in ('gui/tests', 'tests') for p in (ROOT / folder).glob('*.py')
                   if p.name.startswith('test_') or p.name.endswith('_test.py')]
        self.assertGreater(len(scripts), 80)
        self.assertEqual(sorted(scripts), sorted(listed))


if __name__ == '__main__':
    unittest.main()
