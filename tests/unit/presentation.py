"""Check the public diff format with synthetic modules in the build tree."""
from pathlib import Path
from tempfile import TemporaryDirectory
import subprocess
import sys


def diff(a, b, *options):
    with TemporaryDirectory(dir='.') as d:
        x, y = Path(d)/'a.ll', Path(d)/'b.ll'
        x.write_text(a)
        y.write_text(b)
        return subprocess.check_output(
            [sys.argv[1], 'diff', '--before', x, '--after', y, *options],
            text=True)


def source(path):
    return (f'source_filename = "{path}"\n'
            f'@file = private unnamed_addr constant [{len(path)+1} x i8] '
            f'c"{path}\\00", align 1\n')


a, b = source('/obj/a.c'), source('/other/root/a.c')
assert not diff(a, b)
assert diff(a, b, '--keep-paths').count('\n- ') == 2
assert 'source_filename' in diff(a, source('/obj/b.c'))
assert 'align 4' in diff(a, b.replace('align 1', 'align 4'))
assert '@file' in diff(a, b.replace('/other/root/a.c', '/other/root/b.c', 1))
assert '@file' in diff(a, b.replace('c"/other/root/a.c', 'c"/other/root/b.c'))

# Name cycles, a real use-site change, a colliding addition and duplicates.
a = """@x = private unnamed_addr constant i32 8
@y = private unnamed_addr constant i32 3
define ptr @get() noinline optnone { ret ptr @x }
"""
b = a.replace('@x', '@tmp').replace('@y', '@x').replace('@tmp', '@y')
assert not diff(a, b)
assert '@x' in diff(a, b, '--literal-globals')
assert '+ ret ptr @y' in diff(a, b.replace('ret ptr @y', 'ret ptr @x'))
assert '+ @__patchir_new_const_' in diff(a, a.replace('@x', '@z') +
                                       '@x = private unnamed_addr constant i32 9\n')
assert 'align 8' in diff(a, b.replace('i32 3', 'i32 3, align 8'))
assert diff(a.replace('private unnamed_addr ', ''), b.replace('private unnamed_addr ', ''))
assert diff(a.replace('constant', 'global'), b.replace('constant', 'global'))
assert diff(a.replace('i32 3', 'i32 8'), b.replace('i32 3', 'i32 8'))
assert not diff(source('/a/t.c'), source('/bbb/t.c').replace('@file', '@other'))

a = """define i32 @calc(i32 %x) noinline optnone {
  %a = add i32 %x, 9
  %b = xor i32 %a, 17
  %c = mul i32 %b, 4
  ret i32 %c
}
"""
b = a.replace('  %a =', '  br label %next\nnext:\n  %a =')
for x, y in [(a, b), (b, a)]:
    compact = diff(x, y, '--context=0')
    expanded = diff(x, y, '--expand-moves')
    assert '@@ moves @@' in compact and '@@ moves @@' not in expanded
    assert ':1 | %v0 = add' in compact and ':3 | %v2 = mul' in compact
    assert compact.count('add i32') == 1 and expanded.count('add i32') == 2
    assert compact == diff(x, y, '--context=0')
    assert 'br label' in compact
changed = diff(a, b.replace('mul i32 %b, 4', 'mul i32 %b, 6'))
assert ', 4' in changed and ', 6' in changed
