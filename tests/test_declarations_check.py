import unittest
from unittest.mock import patch

import declarations_check as dc


class ScannerTest(unittest.TestCase):
    """The text scanners on small sources."""

    def names(self, found):
        return [name for _, name, _ in found]

    def test_extern_declarations_at_file_and_block_scope(self):
        src = (
            'extern int counter;\n'
            'extern "C" void hook(int a, int b);\n'
            'void f() {\n'
            '    extern bool need_quit; need_quit = true;\n'
            '    { extern void g(uint16_t); g(1); }\n'
            '}\n')
        self.assertEqual(self.names(dc.extern_declarations(src)), ['counter', 'hook', 'need_quit', 'g'])
        self.assertEqual([line for line, _, _ in dc.extern_declarations(src)], [1, 2, 4, 5])

    def test_several_declarators_arrays_and_function_pointers(self):
        src = (
            'extern uint64_t frames, diverged, colors;\n'
            'extern uint8_t snapshot[8192];\n'
            'extern "C" void (*pre_hook)(void);\n'
            'extern std::atomic<int64_t> spins;\n')
        self.assertEqual(self.names(dc.extern_declarations(src)), ['frames', 'diverged', 'colors', 'snapshot', 'pre_hook', 'spins'])

    def test_a_definition_written_with_extern_c_is_not_a_declaration(self):
        src = (
            'extern "C" int v2_boot(uint8_t* s) {\n'
            '    return s != nullptr;\n'
            '}\n'
            'extern "C" { int v2_running = 0; }\n'
            'extern "C" {\n'
            'int  v2_active = 0;\n'
            'long v2_escapes = 0;\n'
            '}\n')
        self.assertEqual(dc.extern_declarations(src), [])
        for name in ('v2_boot', 'v2_running', 'v2_active', 'v2_escapes'):
            self.assertTrue(dc.defines(src, name), name)

    def test_comments_and_strings_are_not_code(self):
        src = (
            '// extern int in_a_comment;\n'
            '/* extern int in_a_block_comment; */\n'
            'const char* text = "extern int in_a_string;";\n'
            'int thousand = 1\'000;   // extern int after_a_digit_separator;\n')
        self.assertEqual(dc.extern_declarations(src), [])

    def test_prototypes_at_file_scope_only(self):
        src = (
            'void v2_mt32_set_mix_rate(uint32_t);\n'
            'static int helper(const uint8_t* s, uint16_t off);\n'
            'extern "C" {\n'
            'uint16_t v2_ail_peek(uint16_t off);\n'
            '}\n'
            'namespace {\n'
            'bool inner(void);\n'
            '}\n'
            'int caller(int x) {\n'
            '    int y = helper(nullptr, 0);\n'
            '    return y;\n'
            '}\n'
            'struct S {\n'
            '    void method(int);\n'
            '};\n')
        self.assertEqual(self.names(dc.prototypes(src)), ['v2_mt32_set_mix_rate', 'helper', 'v2_ail_peek', 'inner'])

    def test_calls_and_statements_are_not_prototypes(self):
        src = (
            'static int once = setup(1, 2);\n'
            'V2StateView view(ds);\n'           # an object definition with arguments reads like a prototype:
            'int main() {\n'                      # the check then asks whether the file defines the name
            '    return compute(3);\n'
            '}\n')
        self.assertEqual(self.names(dc.prototypes(src)), ['view'])

    def test_defines_a_function_and_a_variable(self):
        src = (
            'static void later(uint8_t* s);\n'
            'extern int total;\n'
            'void first(uint8_t* s) { later(s); total++; }\n'
            'static void later(uint8_t* s) {\n'
            '    if (ready(s)) {\n'
            '    }\n'
            '}\n'
            'int total = 0;\n'
            'uint64_t a = 0, b = 0, c = 0;\n'
            'std::atomic<int64_t> calls{0};\n'
            'uint8_t table[4][256];\n')
        for name in ('later', 'first', 'total', 'a', 'b', 'c', 'calls', 'table'):
            self.assertTrue(dc.defines(src, name), name)
        self.assertFalse(dc.defines(src, 'ready'))            # called, not defined
        self.assertFalse(dc.defines('extern int total;\nvoid f() { total = 1; }\n', 'total'))


class RulesTest(unittest.TestCase):
    """check() on a fixture tree: what is reported and what is not."""

    def run_check(self, files, own, orig, hdr_names):
        with patch.object(dc, 'read', side_effect=lambda p: files[p]):
            return dc.check(own=own, orig=orig, hdr_names=hdr_names)

    def test_an_extern_of_a_header_symbol_is_reported_on_both_sides(self):
        files = {
            'src/sdl/a.cpp': 'void f() { extern int v2_frame; v2_frame++; }\n',
            'src/orig.cpp': 'extern "C" void v2_hook(int);\nvoid g() { v2_hook(1); }\n',
        }
        bad = self.run_check(files, ['src/sdl/a.cpp'], ['src/orig.cpp'], {'v2_frame': {'src/sdl/engine/loop.h'}, 'v2_hook': {'src/sdl/engine/loop.h'}})
        self.assertEqual([(p, line) for p, line, _ in bad], [('src/sdl/a.cpp', 1), ('src/orig.cpp', 1)])
        self.assertIn('engine/loop.h', bad[0][2])

    def test_a_plain_prototype_of_a_header_symbol_is_reported(self):
        files = {'src/sdl/a.cpp': 'void v2_mt32_set_mix_rate(uint32_t);\nvoid f() { v2_mt32_set_mix_rate(1); }\n'}
        bad = self.run_check(files, ['src/sdl/a.cpp'], [], {'v2_mt32_set_mix_rate': {'src/sdl/v2_mt32.h'}})
        self.assertEqual(len(bad), 1)

    def test_a_declaration_of_something_defined_elsewhere_is_reported(self):
        files = {'src/sdl/a.cpp': 'extern int somebody_elses;\nvoid other_files(int);\nvoid f() { other_files(somebody_elses); }\n'}
        bad = self.run_check(files, ['src/sdl/a.cpp'], [], {})
        self.assertEqual(sorted(line for _, line, _ in bad), [1, 2])

    def test_forward_declarations_of_the_files_own_symbols_pass(self):
        files = {'src/sdl/a.cpp': (
            'static void later(int);\n'
            'extern int total;\n'
            'void v2_public(int x);\n'                     # its own function, also in its header: a forward declaration
            'void first() { later(1); total++; v2_public(2); }\n'
            'static void later(int) {}\n'
            'int total = 0;\n'
            'void v2_public(int x) { total += x; }\n')}
        self.assertEqual(self.run_check(files, ['src/sdl/a.cpp'], [], {'v2_public': {'src/sdl/a.h'}}), [])

    def test_library_and_third_party_symbols_pass(self):
        files = {'src/sdl/a.cpp': (
            'extern "C" void __gcov_dump(void);\n'
            'extern "C" { void hqxInit(void); void hq2x_32(const uint32_t*, uint32_t*, int, int); }\n'
            'void nsc55_reset(void);\n')}
        self.assertEqual(self.run_check(files, ['src/sdl/a.cpp'], [], {}), [])

    def test_the_originals_own_declarations_are_its_business(self):
        files = {'src/orig.cpp': 'extern uint8_t getPixel(uint8_t plane, uint32_t off);\nextern bool trace_instructions;\n'}
        self.assertEqual(self.run_check(files, [], ['src/orig.cpp'], {}), [])

    def test_a_part_included_by_name_is_checked_as_the_text_of_its_source(self):
        files = {
            'src/sdl/engine/a.cpp': (
                'static int helper(int x) { return x; }\n'
                '#ifndef V2_ONLY\n'
                '#include "engine/fntest/a.inc"\n'
                '#endif\n'),
            'src/sdl/engine/fntest/a.inc': (
                'static int helper(int);\n'                # the source defines it: a forward declaration
                'extern int somebody_elses;\n'
                'extern int v2_frame;\n'
                'int v2_fntest_call_a(int x) { return helper(x) + somebody_elses + v2_frame; }\n'),
        }
        bad = self.run_check(files, ['src/sdl/engine/a.cpp'], [], {'v2_frame': {'src/sdl/engine/loop.h'}})
        self.assertEqual(sorted((p, line) for p, line, _ in bad), [('src/sdl/engine/fntest/a.inc', 2), ('src/sdl/engine/fntest/a.inc', 3)])

    def test_the_generated_executors_parts_and_absent_files_are_not_read(self):
        files = {'src/sdl/gen/exec.cpp': '#include "gen/chunk_01c1.gen.inc"\n#include "engine/fntest/absent.inc"\nint f() { return 1; }\n'}
        self.assertEqual(self.run_check(files, ['src/sdl/gen/exec.cpp'], [], {}), [])

    def test_a_name_declared_by_two_headers_is_reported(self):
        bad = self.run_check({}, [], [], {'v2_vsync_wait_game': {'src/sdl/presenter.h', 'src/sdl/v2_timing.h'}})
        self.assertEqual(len(bad), 1)
        self.assertIn('2 headers', bad[0][2])


class TreeTest(unittest.TestCase):
    def test_the_tree_is_clean(self):
        bad = dc.check()
        self.assertEqual(bad, [], '\n' + '\n'.join('%s:%d: %s' % b for b in bad))

    def test_the_headers_are_seen(self):
        # the scan found the declarations at all (an empty table would make the tree trivially clean)
        names = dc.header_names()
        for name in ('v2_orig_at', 'v2_frame_seen', 'v2_draw_tiles', 'v2_ail_boot', 'myDrawInfo', 'v2_fntest_call_sub_14207'):
            self.assertIn(name, names)
        self.assertEqual(names['v2_frame_seen'], {'src/sdl/engine/loop.h'})

    def test_the_wrapper_files_of_the_engine_are_seen(self):
        # the function tests' wrappers stand in engine/fntest/<file>.inc: the check reads them as parts of the sources
        found = [p for src in dc.own_sources() for p, _ in dc.parts(dc.read(src))]
        self.assertIn('src/sdl/engine/fntest/vm_collision.inc', found)
        self.assertGreaterEqual(len(found), 19)


if __name__ == '__main__':
    unittest.main()
