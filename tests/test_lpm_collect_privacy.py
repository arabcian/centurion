import types, shutil
from pathlib import Path
import subprocess, tempfile, unittest, uuid
script = Path(__file__).resolve().parent.parent / 'lpm-collect.sh'
if not script.exists():  # local standalone staging
    script = Path(__file__).with_name('lpm-collect.sh')
source = script.read_text().split("<<'PY_PRIVACY' || exit 1\n", 1)[1].split("\nPY_PRIVACY\n",1)[0]
p = types.ModuleType('lpm_privacy_test')
exec(compile(source, str(script), 'exec'), p.__dict__)

class Privacy(unittest.TestCase):
    def test_asl(self):
        key='ABC12-ABCDE-ABCDE-ABCDE-ABCDE'
        guid='7f16d5e1-a8b2-4c71-a8c5-b8823f871001'
        record=','.join(hex(i) for i in uuid.UUID(guid).bytes_le+b'AB\x01\x02')
        source=f'''/* serial sensitive-person and {key} */
DefinitionBlock ("private-path", "DSDT", 2, "OEMID", "OEMTABLE", 0)
{{
    Name (_HID, "PNP0C14")
    Name (_WDG, Buffer(20) {{ {record} }})
    Name (SECR, Buffer (4) {{ 0xDE, 0xAD, 0xBE, 0xEF }})
    Name (SNBR, "sensitive-person")
    Method (WMAB, 3, NotSerialized) {{
        If (Arg0 == 0x1234) {{ Return (Arg1) }}
        Return (ToUUID ("{guid}"))
    }}
}}'''
        result=p.filtered_asl(source,['sensitive-person'])
        for secret in (key,'sensitive-person','private-path','0xDE','OEMTABLE'):
            self.assertNotIn(secret,result)
        for expected in ('PNP0C14','Name (_WDG','Method (WMAB, 3','0x1234',guid,'payload removed'):
            self.assertIn(expected,result)
        self.assertIn(record,result)
        self.assertNotIn(record,p.filtered_asl(source,[guid]))
    def test_known_ids(self):
        data='serial: secret\nfoo alice@example.com /home/alice/abc 01:23:45:67:89:ab 192.168.1.2'
        self.assertNotRegex(p.scrub(data,['alice']),r'secret|example.com|/home/|01:23:45|192.168')
    def test_reject_non_asl(self):
        with self.assertRaises(ValueError): p.filtered_asl('raw binary garbage',[])
    @unittest.skipUnless(shutil.which("iasl"), "ACPICA iasl not installed")
    def test_real_iasl(self):
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'test.asl'
            path.write_text('DefinitionBlock ("", "SSDT", 2, "TEST", "TESTTAB", 1) { Method (TST0, 1, NotSerialized) { Return (Arg0) } Name (TEST, "personal-identity") }')
            subprocess.run(['iasl','-p',str(path.with_suffix('')),'-tc',str(path)],check=True,capture_output=True)
            subprocess.run(['iasl','-da','-db','-dl','test.aml'],cwd=tmp,check=True,capture_output=True)
            filtered=p.filtered_asl((Path(tmp)/'test.dsl').read_text(),[])
            self.assertNotIn('personal-identity',filtered)
            self.assertIn('Method (TST0',filtered)
            inputs=Path(tmp)/'tables'; inputs.mkdir()
            output=Path(tmp)/'archive'; output.mkdir()
            scratch=Path(tmp)/'scratch'; scratch.mkdir()
            shutil.copy(Path(tmp)/'test.aml', inputs/'SSDT')
            (inputs/'MSDM').write_bytes(b'PRIVATE-PRODUCT-KEY')
            (inputs/'SSDT2').write_bytes(b'broken')
            self.assertIn('1/1',p.acpi_export(output,scratch,True,[],[inputs]))
            self.assertEqual([x.suffix for x in output.iterdir()],['.dsl'])
            self.assertFalse((scratch/'private-aml').exists())
            self.assertNotIn('personal-identity',next(output.iterdir()).read_text())
    def test_unprivileged(self):
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)
            self.assertIn('not root',p.acpi_export(path,path,False,[]))
if __name__=='__main__': unittest.main()
