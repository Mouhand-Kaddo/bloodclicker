import unittest

from check_rules import check_c_source, check_package, check_size, check_source


class CheckRules(unittest.TestCase):
    def test_comments_are_refused_but_docs_and_urls_pass(self):
        self.assertTrue(check_source("click/a.blood", "let x = 1 // one"))
        self.assertFalse(check_source("click/a.blood", '/// Docs.\nlet u = "https://x"'))
        self.assertFalse(check_source("click/a.blood", "    /// See https://x"))
        self.assertTrue(check_c_source("hands/a.c", "int x; /* one */"))
        self.assertFalse(check_c_source("hands/a.c", 'const char *u = "https://x";'))

    def test_only_hands_reaches_the_real_mouse(self):
        self.assertTrue(check_source("click/a.blood", "pub extern service Sneaky {"))
        self.assertTrue(check_source("app/a.blood", 'fn go() = "SendInput"'))
        self.assertFalse(check_source("hands/a.blood", 'fn go() = "SendInput"'))

    def test_tests_never_press_real_buttons(self):
        self.assertTrue(check_source("app/a_tests.blood", "provide { hands.Win32, hands.Windows } { run() }"))
        self.assertTrue(check_source("hands/a_tests.blood", "provide { Libclick, Linux } { run() }"))
        self.assertTrue(check_source("app/a_tests.blood", "provide { hands.Libtray, hands.WindowsTray } { show() }"))
        self.assertTrue(check_source("hands/a_tests.blood", "provide {\n    Fake,\n    Libclick\n} { run() }"))
        self.assertTrue(check_source("hands/a_tests.blood", "provide { Lab.Desk(Bench { at: Spot {} }), Windows } { run() }"))
        self.assertFalse(check_source("hands/a_tests.blood", "provide { Lab.Desk(Bench {}) } { Windows }"))
        self.assertFalse(check_source("app/a_tests.blood", "provide { FakeHands, FakeClock } { run() }"))
        self.assertFalse(check_source("app/app.blood", "provide { hands.Win32, hands.Windows } { run() }"))

    def test_shells_are_refused(self):
        self.assertTrue(check_source("app/a.blood", 'std.sys.command("sh")'))

    def test_packages_need_tests_and_files_stay_small(self):
        self.assertTrue(check_package("click", ["click/run.blood"]))
        self.assertFalse(check_package("click", ["click/click_tests.blood"]))
        self.assertTrue(check_size("docs/a.png", 2_000_000))


if __name__ == "__main__":
    unittest.main()
