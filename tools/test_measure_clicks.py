import importlib.util
import sys
import unittest
from pathlib import Path
from unittest import mock


@unittest.skipUnless(sys.platform == "win32", "measures clicks on Windows only")
class MeasureClicks(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location("measure_clicks", Path(__file__).with_name("measure-clicks.py"))
        self.tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.tool)
        self.user32 = mock.Mock()
        self.user32.GetSystemMetrics.return_value = 0
        self.tool.user32 = self.user32

    def button(self, state):
        self.user32.GetAsyncKeyState.return_value = state

    def test_a_press_that_is_already_over_is_seen(self):
        self.button(1)
        self.assertTrue(self.tool.was_pressed())
        self.assertFalse(self.tool.is_down())
        self.button(-32768)
        self.assertTrue(self.tool.was_pressed())
        self.assertTrue(self.tool.is_down())
        self.button(0)
        self.assertFalse(self.tool.was_pressed())

    def test_only_a_button_that_is_down_is_let_go(self):
        self.button(1)
        self.tool.release_button()
        self.user32.mouse_event.assert_not_called()
        self.button(-32767)
        self.tool.release_button()
        self.user32.mouse_event.assert_called_once()

    def test_a_failed_run_names_the_press_the_program_in_front_and_who_holds_the_mouse(self):
        with (
            mock.patch.object(self.tool, "program_of", side_effect=["game.exe", "none"]),
            mock.patch.object(self.tool, "administrator_text", return_value="administrator: yes"),
        ):
            said = self.tool.evidence(True)
        self.assertEqual(said, "button pressed: yes, in front: game.exe (administrator: yes), holding the mouse: none")


if __name__ == "__main__":
    unittest.main()
