#!/usr/bin/env python3
from pathlib import Path
import unittest
import re
from sourcebody import whole
root=Path(__file__).resolve().parents[1]
class ViewerContract(unittest.TestCase):
    def test_snapshot_only(self):
        s=(root/'src/calibrationdatadialog.cpp').read_text()
        self.assertIn('QIODevice::ReadOnly',s)
        self.assertIn('f.read((8LL<<20)+1)',s)
        self.assertIn('size()>20000',s)
        self.assertIn('!calibrationcoverage::supportedSignature(sig)',s)
        self.assertIn('QSaveFile out(target)',s)
        self.assertIn('setDirectWriteFallback(false)',s)
        self.assertIn('centurion-signature-%1.json',s)
        self.assertIn('out.write(bytes)',s)
        self.assertIn('hash(bytes,QCryptographicHash::Sha256)',s)
        self.assertNotIn('privileged::',s)
        self.assertNotIn('QProcess',s)
    def test_supported_signature_matches_writer(self):
        rust=(root.parent/'crates/centurion-helpers/src/calib.rs').read_text()
        header=(root/'src/calibrationcoverage.h').read_text()
        writer=re.search(r'pub const SIGNATURE_VERSION: u64 = (\d+);',rust)
        viewer=re.search(r'latestSignatureVersion = (\d+);',header)
        self.assertIsNotNone(writer)
        self.assertIsNotNone(viewer)
        self.assertEqual(writer.group(1),viewer.group(1))
    def test_prediction_and_weight_guards(self):
        s=(root/'src/calibrationdatadialog.cpp').read_text()
        self.assertIn('calibrationmath::prediction(mu.toDouble(),sd.toDouble(),obs.toDouble())',s)
        self.assertIn('gap || group!=previousGroup',s)
        s=whole(root/'src/optimizetab.cpp')
        self.assertIn('effectiveKnown.at(i)',s)
        self.assertIn('values.constBegin()',s)
        self.assertIn('values.constEnd()',s)
if __name__=='__main__': unittest.main(verbosity=2)
