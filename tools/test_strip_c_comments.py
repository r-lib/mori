#!/usr/bin/env python3

import unittest

from strip_c_comments import strip


class StripCommentsTests(unittest.TestCase):
    def test_removes_comments_and_keeps_line_numbers(self):
        source = (
            "/* head\n"
            " * more */\n"
            "int a; // tail\n"
            "int/* gap */b;\n"
            "// spliced \\\n"
            "still comment\n"
            "int c;\n"
        )
        self.assertEqual(strip(source), "\n\nint a;\nint b;\n\n\nint c;\n")

    def test_keeps_comment_markers_inside_literals(self):
        source = (
            'const char *s = "// not /* a */ comment \\" //";\n'
            "char q = '\"'; /* gone */\n"
            "char r = '\\''; // gone\n"
        )
        self.assertEqual(
            strip(source),
            'const char *s = "// not /* a */ comment \\" //";\n'
            "char q = '\"';\n"
            "char r = '\\'';\n",
        )

    def test_keeps_macro_continuations(self):
        source = (
            "#define F(x) \\\n"
            "  do { /* body */ \\\n"
            "    g(x); \\\n"
            "  } while (0)\n"
            "#define G 1 \\ \n"
            "int d;\n"
        )
        self.assertEqual(
            strip(source),
            "#define F(x) \\\n"
            "  do {   \\\n"
            "    g(x); \\\n"
            "  } while (0)\n"
            "#define G 1 \\ \n"
            "int d;\n",
        )

    def test_is_idempotent(self):
        source = "int a; /* one */ // two\n/* three\n */ int b;\n"
        self.assertEqual(strip(strip(source)), strip(source))


if __name__ == "__main__":
    unittest.main()
