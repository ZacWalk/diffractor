"""Registration checks must cover the C text/plural tables in app_text_ids.h and
app_text_english.c, un-escaping must match app_text.c, and a translated mnemonic
must mark a letter."""

from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import check_translations as checker


class RegistrationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.ids = self.root / "app_text_ids.h"
        self.eng = self.root / "app_text_english.c"
        self.paths = patch.multiple(checker, APP_TEXT_IDS_HEADER=self.ids, APP_TEXT_ENGLISH=self.eng)
        self.paths.start()
        self.addCleanup(self.paths.stop)

    def write_tables(
        self,
        text_ids=("DF_TEXT_EMPTY = 0", "DF_T_LOCAL = 1"),
        text_count=2,
        plural_ids=("DF_PLURAL_EMPTY = 0", "DF_P_COUNT = 1"),
        plural_count=2,
        text_english=("{0}", 'DD_STR("Local")'),
        text_names=("{0}", 'DD_STR("local")'),
        plural_english=("{0}", '{DD_STR("One"), DD_STR("Many")}'),
        plural_names=("{0}", 'DD_STR("count")'),
    ):
        self.ids.write_text(
            "typedef enum df_text_id {\n\t" + ",\n\t".join(text_ids) + ",\n} df_text_id;\n"
            f"enum {{ DF_TEXT_COUNT = {text_count} }};\n"
            "typedef enum df_plural_id {\n\t" + ",\n\t".join(plural_ids) + ",\n} df_plural_id;\n"
            f"enum {{ DF_PLURAL_COUNT = {plural_count} }};\n",
            encoding="utf-8",
        )
        self.eng.write_text(
            "const dd_string df_text_english[DF_TEXT_COUNT] = {\n\t" + ",\n\t".join(text_english) + ",\n};\n"
            "const dd_string df_text_names[DF_TEXT_COUNT] = {\n\t" + ",\n\t".join(text_names) + ",\n};\n"
            "const df_plural_text df_plural_english[DF_PLURAL_COUNT] = {\n\t" + ",\n\t".join(plural_english) + ",\n};\n"
            "const dd_string df_plural_names[DF_PLURAL_COUNT] = {\n\t" + ",\n\t".join(plural_names) + ",\n};\n",
            encoding="utf-8",
        )
        return checker.check_app_text_registration()

    def test_valid_tables_pass(self):
        self.assertEqual([], self.write_tables())

    def test_usage_ignores_declarations_and_comments_and_groups_shared_keys(self):
        self.write_tables(text_ids=("DF_TEXT_EMPTY = 0", "DF_T_LOCAL = 1", "DF_T_ALIAS = 2"),
                          text_count=3, text_english=("{0}", 'DD_STR("Local")', 'DD_STR("Local")'),
                          text_names=("{0}", 'DD_STR("local")', 'DD_STR("alias")'))
        (self.root / "app.c").write_text('/* DF_P_COUNT */ df_tt(DF_T_ALIAS); // DF_P_COUNT\n'
                                         'const char *name = "DF_P_COUNT";\n', encoding="utf-8")
        (self.root / "app_text.c").write_text('&next->words.month_january,\n', encoding="utf-8")
        source, _ = checker.analyse({})
        source["January"] = {"singular": "January", "plural": ""}
        groups = checker.translation_usage(source)
        self.assertEqual(["Local"], list(groups["Referenced by ID"]))
        self.assertEqual(["January"], list(groups["Runtime keys"]))
        self.assertEqual({"One": "DF_P_COUNT"}, groups["No reference found"])
        (self.root / "view.h").write_text('DD_STR("Many")', encoding="utf-8")
        self.assertIn("One", checker.translation_usage(source)["Literal only"])

    def test_catalogues_cannot_hide_missing_app_strings(self):
        self.write_tables()
        po = self.root / "fr.po"
        po.write_text('msgid "ctrl"\nmsgstr "Ctrl"\n', encoding="utf-8")
        source, problems = checker.analyse({"fr": checker.load_po_file(po)})
        self.assertEqual({"Local", "One", "ctrl"}, set(source))
        self.assertEqual("Many", source["One"]["plural"])
        self.assertEqual({"Local": {"fr": ["absent"]}, "One": {"fr": ["absent"]}}, dict(problems))

    def test_plural_requires_the_current_english_key_and_a_translation(self):
        self.write_tables()
        po = self.root / "fr.po"
        po.write_text('msgid "Local"\nmsgstr "Local"\n\nmsgid "One"\nmsgid_plural "Old"\n'
                      'msgstr[0] "Un"\nmsgstr[1] ""\n', encoding="utf-8")
        languages = {"fr": checker.load_po_file(po)}
        source, problems = checker.analyse(languages)
        self.assertIn("plural source mismatch", dict(problems)["One"]["fr"])
        self.assertEqual(1, checker.compute_stats(languages, source, problems)["fr"]["missing"])

    def test_omitted_english_entry_fails(self):
        issues = self.write_tables(text_english=("{0}",))
        self.assertEqual(1, len(issues))
        self.assertIn("df_text_english length mismatch", issues[0])

    def test_count_mismatch_fails(self):
        issues = self.write_tables(text_count=3)
        self.assertTrue(any("df_text_id count mismatch" in i for i in issues))

    def test_non_contiguous_enum_fails(self):
        issues = self.write_tables(text_ids=("DF_TEXT_EMPTY = 0", "DF_T_LOCAL = 2"))
        self.assertTrue(any("Non-contiguous enum value" in i for i in issues))

    def test_duplicate_enum_symbol_fails(self):
        issues = self.write_tables(
            text_ids=("DF_TEXT_EMPTY = 0", "DF_T_LOCAL = 1", "DF_T_LOCAL = 2"),
            text_count=3,
            text_english=("{0}", 'DD_STR("A")', 'DD_STR("B")'),
            text_names=("{0}", 'DD_STR("local")', 'DD_STR("local")'),
        )
        self.assertTrue(any("Duplicate enum symbols" in i for i in issues))

    def test_wrong_name_fails(self):
        issues = self.write_tables(text_names=("{0}", 'DD_STR("typo")'))
        self.assertTrue(any("Name mismatch at DF_T_LOCAL" in i for i in issues))

    def test_cross_table_name_collision_fails(self):
        issues = self.write_tables(
            text_ids=("DF_TEXT_EMPTY = 0", "DF_T_SAME = 1"),
            text_names=("{0}", 'DD_STR("same")'),
            plural_ids=("DF_PLURAL_EMPTY = 0", "DF_P_SAME = 1"),
            plural_names=("{0}", 'DD_STR("same")'),
        )
        self.assertTrue(any("Names registered in both text and plural tables" in i for i in issues))

    def test_empty_english_string_fails(self):
        issues = self.write_tables(text_english=("{0}", 'DD_STR("")'))
        self.assertTrue(any("Empty English string" in i for i in issues))

    def test_missing_file_returns_error(self):
        self.ids.unlink(missing_ok=True)
        issues = checker.check_app_text_registration()
        self.assertIn("ERROR:", issues[0])


class UnescapeTests(unittest.TestCase):
    def test_unescape_matches_c_po_loader(self):
        self.assertEqual("a\nb\tc\rd\"e\\f", checker.un_escape(r'"a\nb\tc\rd\"e\\f"'))
        self.assertEqual(r"\n", checker.un_escape(r'"\\n"'))
        self.assertEqual("ok", checker.un_escape('msgstr "ok";'))


class AcceleratorTests(unittest.TestCase):
    def test_a_marker_may_move_to_the_start_of_any_word(self):
        for src, got in (("&Cancel", "&Annuler"), ("As &AVIF", "Au &format AVIF"), ("&Analyze", "分析(&A)")):
            self.assertEqual([], checker.accelerator_issues(src, got), got)

    def test_a_marker_inside_a_word_marks_nothing(self):
        for src, got in (("&Cancel", "A&nnuler"), ("&Tag", "É&tiqueter"), ("&Open", "От&крыть")):
            self.assertEqual(
                ["accelerator marker '&' is not at the start of a word, so it is shown as text"],
                checker.accelerator_issues(src, got),
                got,
            )


if __name__ == "__main__":
    unittest.main()
