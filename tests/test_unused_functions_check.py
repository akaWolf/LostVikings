#!/usr/bin/env python3
"""Unit tests of tests/unused_functions_check.py: each rule on a source of a few lines — and the tree itself.

    python3 tests/test_unused_functions_check.py
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import unused_functions_check as uf

A, B, H = 'src/sdl/engine/a.cpp', 'src/sdl/b.cpp', 'src/sdl/engine/a.h'


class Small(unittest.TestCase):
    """The checker over two sources and a header."""

    def setUp(self):
        self.src = {
            H: 'void v2_step(GameState& g);   // the step\nint v2_count(void);\n',
            A: ('void v2_step(GameState& g) {\n'
                '    g.x(1);\n'
                '}\n'
                'int v2_count(void) { return 3; }\n'),
            B: ('static int twice(int n) { return 2 * n; }\n'
                'int main(int argc, char** argv) {\n'
                '    v2_step(g); return twice(v2_count());\n'
                '}\n'),
        }

    def errors(self, defined_in=None):
        return uf.check(self.src, defined_in or set(self.src))

    def test_every_function_called(self):
        self.assertEqual(self.errors(), [])

    def test_a_function_nobody_calls(self):
        self.src[B] = self.src[B].replace('v2_step(g); ', '')
        self.assertEqual(self.errors(), ['src/sdl/engine/a.cpp:1: nothing calls v2_step'])

    def test_a_declaration_a_comment_and_a_string_are_no_calls(self):
        self.src[B] = self.src[B].replace('v2_step(g); ', '/* v2_step(g); */ puts("v2_step"); // v2_step\n')
        self.src[B] += 'void v2_step(GameState& g);\n'
        self.assertEqual(self.errors(), ['src/sdl/engine/a.cpp:1: nothing calls v2_step'])

    def test_an_address_taken_is_a_use(self):
        self.src[B] = self.src[B].replace('v2_step(g); ', 'auto f = &v2_step; f(g); ')
        self.assertEqual(self.errors(), [])

    def test_a_call_from_a_source_that_is_not_asked_about(self):
        self.assertEqual(self.errors({A}), [])

    def test_a_label_in_front_of_a_call_is_no_head(self):
        # the translated original: a procedure's label at the margin, a call on the next line
        self.src[B] = self.src[B].replace('v2_step(g); ', '')
        self.src['src/vikings.exe_seg000.cpp'] = 'sub_15972:\n\tv2_step(g);\n'
        self.assertEqual(self.errors({A, B}), [])

    def test_a_marked_function_with_a_use(self):
        self.src[A] = self.src[A].replace('void v2_step', '[[maybe_unused]] void v2_step')
        self.assertEqual(self.errors(), ['src/sdl/engine/a.cpp:1: v2_step is marked [[maybe_unused]] and has 1 uses'])

    def test_a_replica_nobody_calls(self):
        self.src[A] += ('// sub_1237F: the busy wait\n[[maybe_unused]] static void v2_wait_1237f(GameState& g) {\n    (void)g;\n}\n'
                        '// sub_141f7/fb: skips. DEAD CODE\n'
                        '[[maybe_unused]] static void v2_skip2_141f7(V2VM& vm) { vm.pc += 2; }   // ADD bx, 2\n'
                        '[[maybe_unused]] static void v2_skip3_141fb(V2VM& vm) { vm.pc += 3; }\n')
        self.assertEqual(self.errors(), [])

    def test_a_marked_function_that_is_no_replica(self):
        self.src[A] += '// the old loader\n[[maybe_unused]] static void v2_load(GameState& g) { (void)g; }\n'
        self.assertEqual(len(self.errors()), 1)
        self.src[A] = self.src[A].replace('// the old loader', '// sub_11080: the loader')
        self.assertEqual(self.errors(), [])
        self.src[B] += '// sub_11080: a runner of its unit\n[[maybe_unused]] static void run(int n) { (void)n; }\n'
        self.assertEqual(len(self.errors()), 1, 'a replica stands in the engine')


class Tree(unittest.TestCase):
    def test_the_tree(self):
        self.assertEqual(uf.main(), 0)


if __name__ == '__main__':
    unittest.main()
