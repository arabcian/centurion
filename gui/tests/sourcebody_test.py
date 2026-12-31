#!/usr/bin/env python3
"""The function cutter of the source checks (sourcebody.py)."""
import unittest

from sourcebody import body


class BodyTest(unittest.TestCase):
    def test_a_declaration_and_a_call_are_passed_over(self):
        source = 'void A::f(int);\nint x = g(A::f(1));\nvoid A::f(int n) { if (n) { g(); } }\nvoid A::h() {}\n'
        self.assertEqual('void A::f(int n) { if (n) { g(); } }', body(source, 'void A::f('))

    def test_braces_in_text_and_comments_do_not_count(self):
        cpp = 'void f() { a("}"); b(\'}\'); // }\n /* } */ c(R"x(})x"); d(\'\\\'\'); }\nint after;'
        self.assertEqual(cpp[:cpp.index('\nint after')], body(cpp, 'void f('))
        rust = "fn f<'a>(s: &'a str) -> Vec<&'a str> { g(r#\"}\"}\"#); s.split('}').collect() }\nfn after() {}"
        self.assertEqual(rust[:rust.index('\nfn after')], body(rust, 'fn f<'))

    def test_a_block_inside_the_parameters_is_not_the_body(self):
        self.assertEqual('void f(Q o = {}) { g(); }', body('void f(Q o = {}) { g(); }', 'void f('))

    def test_a_missing_function_is_an_error(self):
        with self.assertRaises(AssertionError):
            body('void f();', 'void f(')
        with self.assertRaises(AssertionError):
            body('void f() {}', 'void g(')


if __name__ == '__main__':
    unittest.main()
