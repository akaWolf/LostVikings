#!/usr/bin/env python3
"""Unit tests of tests/debug_vars_check.py: the Makefile's source lists, the preprocessor's conditions, the scan of
the reads, the table's rows — and the tree itself.

    python3 tests/test_debug_vars_check.py
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import debug_vars_check as dv

GW, GH, TW, TH = dv.GW, dv.GH, dv.TW, dv.TH
ALL = GW | GH | TW | TH

MAKEFILE = (
    'ifdef TEST\n'
    'VERIFY_SRCS := \\\n'
    '  src/sdl/verify/judge.cpp\n'
    'endif\n'
    'ENGINE_SRCS := \\\n'
    '  src/sdl/engine/loop.cpp \\\n'
    '  $(VERIFY_SRCS) \\\n'
    '  src/sdl/debug/vars.cpp\n'
    'ifndef TEST\n'
    'CXX_SRCS := \\\n'
    '  src/sdl/v2_main.cpp \\\n'
    '  $(ENGINE_SRCS)\n'
    'ifndef HEADLESS\n'
    'CXX_SRCS += src/sdl/audio_device.cpp\n'
    'endif\n'
    'else\n'
    'CXX_SRCS := \\\n'
    '  src/vikings.exe_seg000.cpp \\\n'
    '  $(ENGINE_SRCS)\n'
    'endif\n'
    'ifdef HEADLESS\n'
    'CXX_SRCS += \\\n'
    '  src/sdl/headless/headless_dump.cpp\n'
    'endif\n'
    'C_SRCS := src/c/a.c\n'
    'all:\n'
    '\t$(CXX) -o game $(CXX_SRCS)\n')

HEAD = (
    'namespace {\n'
    'enum : unsigned { gw = 1, gh = 2, tw = 4, th = 8,\n'
    '                  all = gw | gh | tw | th, game = gw | gh, test = tw | th, headless = gh | th, windowed = gw | tw };\n'
    'const Var k_vars[] = {\n')


def table(*rows):
    return HEAD + ''.join(rows) + '};\n}\n'


class MakefileTest(unittest.TestCase):
    def test_the_four_configurations_get_their_lists(self):
        by = dv.makefile_sources(MAKEFILE)
        self.assertEqual(by[GW], {'src/sdl/v2_main.cpp', 'src/sdl/engine/loop.cpp', 'src/sdl/debug/vars.cpp', 'src/sdl/audio_device.cpp'})
        self.assertEqual(by[GH], {'src/sdl/v2_main.cpp', 'src/sdl/engine/loop.cpp', 'src/sdl/debug/vars.cpp', 'src/sdl/headless/headless_dump.cpp'})
        self.assertEqual(by[TW], {'src/vikings.exe_seg000.cpp', 'src/sdl/engine/loop.cpp', 'src/sdl/verify/judge.cpp', 'src/sdl/debug/vars.cpp'})
        self.assertEqual(by[TH], {'src/vikings.exe_seg000.cpp', 'src/sdl/engine/loop.cpp', 'src/sdl/verify/judge.cpp', 'src/sdl/debug/vars.cpp',
                                  'src/sdl/headless/headless_dump.cpp'})

    def test_a_condition_on_another_variable_around_the_lists_is_refused(self):
        with self.assertRaises(ValueError):
            dv.makefile_sources('ifdef WIN\nCXX_SRCS := src/sdl/win.cpp\nendif\n')
        with self.assertRaises(ValueError):
            dv.makefile_sources('ifeq ($(WIN),1)\nCXX_SRCS := src/sdl/win.cpp\nendif\n')

    def test_a_condition_on_another_variable_elsewhere_is_no_concern(self):
        by = dv.makefile_sources('ifeq ($(WIN),1)\nCC := mingw\nelse\nCC := gcc\nendif\nCXX_SRCS := src/sdl/a.cpp\n')
        self.assertEqual(by[GW], {'src/sdl/a.cpp'})

    def test_a_recipe_line_is_not_an_assignment(self):
        by = dv.makefile_sources('CXX_SRCS := src/sdl/a.cpp\nall:\n\tCXX_SRCS := src/sdl/b.cpp\n')
        self.assertEqual(by[TH], {'src/sdl/a.cpp'})


class ConditionTest(unittest.TestCase):
    GAME = {'V2_ONLY': True, 'HEADLESS': False}
    TEST_H = {'V2_ONLY': False, 'HEADLESS': True}

    def test_defined_and_its_combinations(self):
        self.assertIs(dv.cond3('defined(V2_ONLY) && !defined(HEADLESS)', self.GAME), True)
        self.assertIs(dv.cond3('defined(V2_ONLY) && !defined(HEADLESS)', self.TEST_H), False)
        self.assertIs(dv.cond3('defined V2_ONLY || defined HEADLESS', self.TEST_H), True)
        self.assertIs(dv.cond3('!(defined(V2_ONLY))', self.GAME), False)

    def test_what_the_check_does_not_know_stays_unknown(self):
        self.assertIsNone(dv.cond3('defined(__linux__)', self.GAME))
        self.assertIsNone(dv.cond3('SDL_VERSION_ATLEAST(2, 0, 18)', self.GAME))
        self.assertIsNone(dv.cond3('M2CDEBUG >= 2', self.GAME))
        # ... unless the known part decides it
        self.assertIs(dv.cond3('defined(__linux__) && defined(HEADLESS)', self.GAME), False)
        self.assertIs(dv.cond3('defined(__linux__) || defined(V2_ONLY)', self.GAME), True)

    def test_numbers(self):
        self.assertIs(dv.cond3('0', self.GAME), False)
        self.assertIs(dv.cond3('1', self.GAME), True)

    def masks(self, src):
        return dv.line_masks(dv.without_comments(src))

    def test_the_lines_of_a_conditional_block(self):
        m = self.masks(
            'a\n'
            '#ifdef V2_ONLY\n'
            'game\n'
            '#else\n'
            'test\n'
            '#endif\n'
            'b\n')
        self.assertEqual([m[0], m[2], m[4], m[6]], [ALL, GW | GH, TW | TH, ALL])

    def test_elif_and_nesting(self):
        m = self.masks(
            '#ifdef V2_ONLY\n'
            'game\n'
            '#elif defined(HEADLESS)\n'
            'test headless\n'
            '#else\n'
            'test windowed\n'
            '#endif\n'
            '#ifndef V2_ONLY\n'
            '#ifdef HEADLESS\n'
            'test headless again\n'
            '#endif\n'
            '#endif\n')
        self.assertEqual([m[1], m[3], m[5], m[9]], [GW | GH, TH, TW, TH])

    def test_an_unknown_condition_keeps_both_branches(self):
        m = self.masks(
            '#ifdef __linux__\n'
            'linux\n'
            '#else\n'
            'elsewhere\n'
            '#endif\n'
            '#if 0\n'
            'never\n'
            '#endif\n')
        self.assertEqual([m[1], m[3], m[6]], [ALL, ALL, 0])

    def test_a_condition_inside_a_comment_is_no_condition(self):
        m = self.masks('// #ifdef V2_ONLY\nline\n/*\n#if 0\n*/\nline\n')
        self.assertEqual([m[1], m[5]], [ALL, ALL])


class ReadsTest(unittest.TestCase):
    def reads(self, src):
        return dv.reads('src/sdl/a.cpp', dv.without_comments(src))

    def test_the_accessors_and_their_names(self):
        src = (
            'static const bool on = dbg::is_set("V2_A");\n'
            'if (dbg::is_one("V2_B") || dbg::is_zero("V2_C")) {}\n'
            'const char* e = dbg::var("V2_D"); int n = dbg::num_if_set("V2_E", -1) + dbg::num_if_value("V2_F", 0);\n'
            'bool v = dbg::has_value( "V2_G" );\n')
        self.assertEqual(self.reads(src), [
            (1, 'is_set', 'V2_A'), (2, 'is_one', 'V2_B'), (2, 'is_zero', 'V2_C'), (3, 'var', 'V2_D'),
            (3, 'num_if_set', 'V2_E'), (3, 'num_if_value', 'V2_F'), (4, 'has_value', 'V2_G')])

    def test_a_read_without_a_literal_and_what_is_no_read(self):
        src = (
            'const char* e = dbg::var(name);\n'
            'if (dbg::list_if_asked(argc, argv)) return 0;\n'
            '// dbg::is_set("V2_IN_A_COMMENT")\n'
            'const char* url = "http://x"; bool on = dbg::is_set("V2_AFTER_A_STRING");\n')
        self.assertEqual(self.reads(src), [(1, 'var', None), (4, 'is_set', 'V2_AFTER_A_STRING')])

    def test_direct_calls(self):
        src = (
            'const char* e = getenv("V2_RAW");\n'
            'if (_l < 0) _l = getenv("V2_FLAG") ? 1 : 0;\n'
            'if (getenv("V2_GATE") && n < 40) {}\n'
            'if (getenv("V2_IF")) {}\n'
            'const char* h = std::getenv(name); const char* s = SDL_getenv("HOME");\n'
            'setenv("SDL_VIDEODRIVER", "dummy", 1);\n')
        self.assertEqual(self.reads(src), [
            (1, 'getenv', 'V2_RAW'), (2, 'getenv:is_set', 'V2_FLAG'), (3, 'getenv:is_set', 'V2_GATE'), (4, 'getenv:is_set', 'V2_IF'),
            (5, 'getenv', None), (5, 'getenv', 'HOME')])


class TableTest(unittest.TestCase):
    def test_rows_on_one_line_and_on_several(self):
        text = dv.without_comments(table(
            '    { "V2_A", "", all, "what A does" },\n',
            '    { "V2_B", "<dir>:<from>-<to>", gh | th,\n'
            '      "the first half "\n'
            '      "and the second" },   // a comment\n'))
        rows = dv.table_rows(text)
        self.assertEqual([(r[0], r[1], r[2], r[3]) for r in rows], [
            ('V2_A', '', ALL, 'what A does'), ('V2_B', '<dir>:<from>-<to>', GH | TH, 'the first half and the second')])
        self.assertEqual(rows[1][4], 6)

    def test_the_build_constants(self):
        self.assertEqual(dv.table_constants(dv.without_comments(HEAD)), dv.MASKS)

    def test_the_name_of_a_mask(self):
        self.assertEqual(dv.mask_name(ALL), 'all')
        self.assertEqual(dv.mask_name(TW | TH), 'test')
        self.assertEqual(dv.mask_name(GW | TH), 'gw | th')


class CheckTest(unittest.TestCase):
    """The whole check on a small tree."""
    HEADER = 'namespace dbg { inline const char* var(const char* name) { return getenv(name); } }\n'

    def run_check(self, sources, rows):
        files = {dv.HEADER: self.HEADER, dv.TABLE: table(*rows)}
        files.update(sources)
        return dv.check(files, MAKEFILE)

    def test_a_clean_tree(self):
        sources = {
            'src/sdl/engine/loop.cpp': (
                '#include "debug/vars.h"\n'
                'void f() { static const bool a = dbg::is_set("V2_A"); const char* b = dbg::var("V2_B"); }\n'
                '#ifdef V2_ONLY\n'
                'void g() { if (dbg::is_one("V2_G")) {} }\n'
                '#endif\n'),
            'src/sdl/verify/judge.cpp': 'void j() { if (dbg::is_zero("V2_J")) {} }\n',
            'src/sdl/audio_device.cpp': 'void a() { if (dbg::has_value("V2_W")) {} }\n',
            'src/vikings.exe_seg000.cpp': 'void o() { static int l = -1; if (l < 0) l = getenv("V2_O") ? 1 : 0; }\n',
        }
        rows = [
            '    { "V2_A", "", all, "a" },\n',
            '    { "V2_B", "<file>", all, "b" },\n',
            '    { "V2_G", "1", game, "g" },\n',
            '    { "V2_J", "0", test, "j" },\n',
            '    { "V2_O", "", test, "o" },\n',
            '    { "V2_W", "<text>", gw, "w" },\n',
        ]
        self.assertEqual(self.run_check(sources, rows), [])

    def one(self, sources, rows, needle):
        errors = self.run_check(sources, rows)
        self.assertEqual(len(errors), 1, errors)
        self.assertIn(needle, errors[0])

    def test_a_direct_call_in_the_ports_code(self):
        self.one({'src/sdl/engine/loop.cpp': 'void f() { if (getenv("V2_A")) {} }\n'}, [], 'getenv is called directly')

    def test_a_read_that_does_not_name_its_variable(self):
        self.one({'src/sdl/engine/loop.cpp': 'void f(const char* n) { dbg::var(n); }\n'}, [], 'not named by a string literal')

    def test_a_read_without_a_row_and_a_row_without_a_read(self):
        self.one({'src/sdl/engine/loop.cpp': 'void f() { dbg::is_set("V2_A"); }\n'}, [], 'V2_A has no row')
        self.one({}, ['    { "V2_A", "", all, "a" },\n'], 'V2_A is read nowhere')

    def test_the_builds_of_a_row(self):
        src = {'src/sdl/verify/judge.cpp': 'void j() { dbg::is_set("V2_J"); }\n'}
        self.one(src, ['    { "V2_J", "", all, "j" },\n'], 'its builds are all, and the builds that read it are test')
        # two reads: the union of their builds
        src = {'src/sdl/verify/judge.cpp': 'void j() { dbg::is_set("V2_J"); }\n',
               'src/sdl/v2_main.cpp': 'void m() { dbg::is_set("V2_J"); }\n'}
        self.assertEqual(self.run_check(src, ['    { "V2_J", "", all, "j" },\n']), [])

    def test_a_header_is_read_where_it_is_included(self):
        src = {'src/sdl/v2_timing.h': 'inline bool fast() { return dbg::is_one("V2_FAST"); }\n',
               'src/sdl/verify/judge.cpp': '#include "v2_timing.h"\n',
               'src/sdl/engine/loop.cpp': '#ifndef V2_ONLY\n#include "v2_timing.h"\n#endif\n'}
        self.assertEqual(self.run_check(src, ['    { "V2_FAST", "1", test, "fast" },\n']), [])
        src['src/sdl/v2_main.cpp'] = '#include "v2_timing.h"\n'
        self.assertEqual(self.run_check(src, ['    { "V2_FAST", "1", all, "fast" },\n']), [])

    def test_a_file_no_build_compiles(self):
        errors = self.run_check({'src/sdl/stray.cpp': 'void s() { dbg::is_set("V2_S"); }\n'}, ['    { "V2_S", "", all, "s" },\n'])
        self.assertTrue(any('no build of the Makefile compiles' in e for e in errors), errors)

    def test_the_form_follows_the_reads(self):
        loop = 'src/sdl/engine/loop.cpp'
        self.one({loop: 'void f() { dbg::is_set("V2_A"); }\n'}, ['    { "V2_A", "1", all, "a" },\n'], 'every read is is_set')
        self.one({loop: 'void f() { dbg::is_one("V2_A"); }\n'}, ['    { "V2_A", "<n>", all, "a" },\n'], 'every read is is_one')
        self.one({loop: 'void f() { dbg::is_zero("V2_A"); }\n'}, ['    { "V2_A", "", all, "a" },\n'], 'every read is is_zero')
        self.one({loop: 'void f() { dbg::is_set("V2_A"); dbg::var("V2_A"); }\n'}, ['    { "V2_A", "", all, "a" },\n'], 'needs a form')
        # a flag read by is_one in one place and by is_set in another keeps the form of the stricter read
        self.assertEqual(self.run_check({loop: 'void f() { dbg::is_set("V2_A"); dbg::is_one("V2_A"); }\n'}, ['    { "V2_A", "1", all, "a" },\n']), [])

    def test_order_duplicates_descriptions_and_constants(self):
        loop = {'src/sdl/engine/loop.cpp': 'void f() { dbg::is_set("V2_A"); dbg::is_set("V2_B"); }\n'}
        self.one(loop, ['    { "V2_B", "", all, "b" },\n', '    { "V2_A", "", all, "a" },\n'], 'not in alphabetical order')
        self.one(loop, ['    { "V2_A", "", all, "a" },\n', '    { "V2_A", "", all, "a" },\n', '    { "V2_B", "", all, "b" },\n'], 'has two rows')
        self.one(loop, ['    { "V2_A", "", all, "" },\n', '    { "V2_B", "", all, "b" },\n'], 'no description')
        files = {dv.HEADER: self.HEADER, dv.TABLE: table().replace('th = 8', 'th = 16')}
        errors = dv.check(files, MAKEFILE)
        self.assertTrue(any('the build constant th' in e for e in errors), errors)


class TreeTest(unittest.TestCase):
    def test_the_tree_is_clean(self):
        errors = dv.check()
        self.assertEqual(errors, [], '\n' + '\n'.join(errors))

    def test_the_reads_and_the_rows_are_seen(self):
        # the scan found something at all (an empty scan would make the tree trivially clean)
        files = {f: dv.without_comments(dv.read(f)) for f in dv.scanned_files()}
        rows = dv.table_rows(files[dv.TABLE])
        names = [r[0] for r in rows]
        self.assertGreaterEqual(len(rows), 100)
        for name in ('V2_DSHASH', 'V2_FLIP_DUMP', 'FNSELFTEST', 'HEADLESS_KEEP_GOING', 'V2_FAST_VSYNC'):
            self.assertIn(name, names)
        by = {r[0]: r for r in rows}
        self.assertEqual(by['V2_FAST_VSYNC'][2], TH)              # the original's translation, under #elif defined(HEADLESS)
        self.assertEqual(by['HEADLESS_KEEP_GOING'][2], GH | TH)   # headless/headless_dump.cpp
        self.assertEqual(by['FNSELFTEST'][2], TW | TH)            # v2_fn_test.cpp
        self.assertEqual(by['V2_LOAD_STATE'][2], GW | GH)         # v2_main.cpp
        n_reads = sum(len(dv.reads(f, t)) for f, t in files.items())
        self.assertGreaterEqual(n_reads, 200)

    def test_the_makefile_lists_are_read(self):
        by = dv.makefile_sources(dv.read('Makefile'))
        self.assertIn('src/sdl/v2_main.cpp', by[GW])
        self.assertNotIn('src/sdl/v2_main.cpp', by[TH])
        self.assertIn('src/vikings.exe_seg000.cpp', by[TW])
        self.assertIn('src/sdl/verify/judge.cpp', by[TH])
        self.assertNotIn('src/sdl/verify/judge.cpp', by[GH])
        self.assertIn('src/sdl/audio_device.cpp', by[GW])
        self.assertNotIn('src/sdl/audio_device.cpp', by[GH])
        self.assertIn('src/sdl/headless/headless_dump.cpp', by[GH])
        for bit in (GW, GH, TW, TH):
            self.assertIn('src/sdl/debug/vars.cpp', by[bit])


if __name__ == '__main__':
    unittest.main()
