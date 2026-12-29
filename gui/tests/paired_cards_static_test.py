#!/usr/bin/env python3
"""Cards shown side by side must share their row's height (one bottom edge), and a page icon must be its own."""
import pathlib, re, unittest

SRC = pathlib.Path(__file__).resolve().parents[1] / "src"


class PairedCards(unittest.TestCase):
    def test_amd_gpu_boxes_use_one_grid(self):
        body = (SRC / "amdgputab.cpp").read_text()
        self.assertNotIn("leftColumn", body, "independent columns give side-by-side boxes different heights")
        self.assertIn("new pageparts::FoldGrid(2, FORM_GAP)", body)

    def test_intel_pairs_are_not_top_aligned_in_the_grid(self):
        body = (SRC / "inteltab.cpp").read_text()
        self.assertIsNone(re.search(r"addWidget\(row\[[01]\], r, [01], Qt::AlignTop\)", body))

    def test_amd_gpu_icon_differs_from_cpu_curve(self):
        body = (SRC / "experimentalui.h").read_text()
        self.assertNotIn('page == QLatin1String("Ryzen Curve") || page == QLatin1String("AMD GPU")', body)
        self.assertIn('page == QLatin1String("AMD GPU")) {', body)

    def test_firmware_has_its_own_fw_icon(self):
        body = (SRC / "experimentalui.h").read_text()
        self.assertIn('page == QLatin1String("Firmware")) {', body)
        self.assertIn("// F", body)
        self.assertIn("// W", body)


if __name__ == "__main__":
    unittest.main()
