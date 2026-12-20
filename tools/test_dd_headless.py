#!/usr/bin/env python3
# Purpose: Verify the build backend routes headless and focused tests to the right runner.
import importlib.util
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("diffractor_build", Path(__file__).with_name("dd.py"))
backend = importlib.util.module_from_spec(spec)
spec.loader.exec_module(backend)


class HeadlessLabels(unittest.TestCase):
    def invoke(self, *arguments):
        selected = []
        with patch.object(sys, "argv", ["dd", *arguments]), \
                patch.dict(backend.COMMANDS, {"test": selected.append}), \
                patch("sys.stderr"):
            backend.main()
        return selected

    def test_consumes_headless_label(self):
        result = self.invoke("test", "--label", "^headless$", "--test:*layout*")
        self.assertEqual(len(result), 1)
        self.assertEqual(result[0].rest, ["--test:*layout*"])

    def test_unlabelled_tests_still_work(self):
        self.assertEqual(len(self.invoke("test")), 1)

    def test_empty_selection_fails(self):
        with self.assertRaises(SystemExit) as failure:
            self.invoke("test", "--label", "never")
        self.assertEqual(failure.exception.code, 2)

    def test_invalid_regex_fails(self):
        with self.assertRaises(SystemExit) as failure:
            self.invoke("test", "--label", "[")
        self.assertEqual(failure.exception.code, 2)

    def test_other_commands_reject_label(self):
        with self.assertRaises(SystemExit) as failure:
            self.invoke("build", "--label", "headless")
        self.assertEqual(failure.exception.code, 2)

    def test_gate_uses_ctest_and_focused_runs_use_the_separate_test_program(self):
        root = Path("/repo")
        build = root / "build"
        gate = [str(Path("/bin/ctest")), "--test-dir", str(build), "-R", r"^diffractor\.",
                "--output-on-failure", "--no-tests=error"]
        for windows, rest, command in [
            (False, [], gate),
            (True, [], gate),
            (False, ["--test-temp:/scratch"], [str(build / "diffractor-tests"), "--test", "--test-temp:/scratch"]),
            (True, ["/test:*layout*"], [str(root / "exe" / "diffractor32-tests-d.exe"), "/test", "/test:*layout*"]),
        ]:
            with self.subTest(windows=windows, rest=rest), \
                    patch.object(backend, "REPO_ROOT", root), \
                    patch.object(backend, "find_cmake", return_value="/bin/cmake"), \
                    patch.object(backend, "build_dir", return_value=build), \
                    patch.object(Path, "exists", return_value=True), \
                    patch.object(backend, "is_windows", return_value=windows), \
                    patch.object(backend, "run", return_value=0) as run, self.assertRaises(SystemExit) as result:
                backend.cmd_test(SimpleNamespace(rest=rest, arch="x86", config="Debug"))
            self.assertEqual(result.exception.code, 0)
            run.assert_called_once_with(command, check=False)


if __name__ == "__main__":
    unittest.main()
