"""Each lit invocation gets its own input files and exact diff assertions."""
import subprocess as sp
import sys
import tempfile
from pathlib import Path
from time import perf_counter

exe, case = sys.argv[1:]
root = Path(__file__).resolve().parent.parent
base = (root/'examples/constant/before.ll').read_text()
phi = (root/'examples/phi/before.ll').read_text()
simple = 'define i32 @f(i32 %a, i32 %b) { %x = add i32 %a, 1\n ret i32 %x }'
temp = tempfile.TemporaryDirectory()
work = Path(temp.name)


def run(a, b, *options, fail=False):
    args = [exe, 'diff']
    for side, data in [('before', a), ('after', b)]:
        if isinstance(data, str):
            path = work / (side+'.ll')
            path.write_text(data)
        else:
            path = data
        args.extend(['--'+side, path])
    p = sp.run([*args, *options], capture_output=True, text=True, timeout=30)
    assert (p.returncode > 0 if fail else p.returncode == 0), (p.stderr,p.stdout[:500])
    if fail:
        assert p.stderr
        return p.stderr
    return p.stdout


def check(a,b,removed,added,*expected):
    s = run(a,b)
    assert s.startswith('diff --patchir\n') if removed+added else s == '', s[:500]
    assert (s.count('\n- '),s.count('\n+ ')) == (removed,added), s[:1000]
    for word in expected:
        assert word in s, (word,s[:1000])


inserted = base.replace(' %3 =',' %tmp = sub i32 %2, 1\n %3 =')
changed = base.replace('10','20')
mem = '''define void @f(ptr %p) {
 %g = getelementptr i32, ptr %p, i64 1
 %x = load i32, ptr %g, align 4
 store i32 %x, ptr %p, align 4
 ret void
}'''
if case == 'identical':
    check(base,base,0,0)
elif case == 'ssa':
    check(base,base.replace('%0','%10').replace('%2','%22').replace('%3','%39'),0,0)
elif case == 'labels':
    check(phi,phi.replace('left','aa').replace('right','bb').replace('merge','cc'),0,0)
elif case == 'order':
    check(phi,phi.replace('left','red').replace('right','blue').replace(
        'red:\n br label %merge\nblue:', 'blue:\n br label %merge\nred:'),0,0)
elif case == 'insert':
    check(base,inserted,0,1,'+ %new_v0 = sub')
elif case == 'delete':
    check(inserted,base,1,0,'- %old_v0 = sub')
elif case == 'constant':
    check(base,changed,1,1,'- %v0 = add i32 %arg0, 10\n+ %v0 = add i32 %arg0, 20')
elif case == 'operand':
    check(simple,simple.replace('add i32 %a','add i32 %b'),1,1,'+ %v0 = add i32 %arg1')
elif case == 'cascade':
    check(base,(root/'examples/constant/after.ll').read_text(),1,1,'  %v1 = mul i32 %v0, 2','  ret i32 %v1')
elif case == 'phi_order':
    check(phi,(root/'examples/phi/after.ll').read_text(),0,0)
elif case == 'phi_value':
    check(phi,phi.replace('[2,','[9,'),1,1,'[ 9, %bb2 ]')
elif case == 'branch':
    a = 'define i32 @f(i1 %c){ br i1 %c, label %a, label %b\na: ret i32 1\nb: ret i32 2 }'
    check(a,a.replace('%a, label %b','%b, label %a'),1,1,'+ br i1 %arg0, label %bb2, label %bb1')
elif case == 'add_function':
    check('',base,0,4,'+ define i32 @calculate')
elif case == 'remove_function':
    check(base,'',4,0,'- define i32 @calculate')
elif case == 'signature':
    check(simple,simple.replace('i32 %b','i64 %b'),1,1,'i64 %new_arg')
elif case == 'attribute':
    check(simple,simple.replace(') {',') nounwind {'),1,1,'nounwind')
elif case == 'debug':
    src=work/'debug.c'
    src.write_text('int foo(int x){return x+4;}')
    paths=[work/'debug.ll',work/'plain.ll']
    for g,path in zip(['-g','-g0'],paths):
        sp.check_call(['clang','-S','-emit-llvm','-O0',g,src,'-o',path])
    check(*paths,0,0)
elif case == 'target':
    a = 'declare void @a()\ndeclare void @b()\ndefine void @f(){ call void @a()\n ret void }'
    check(a,a.replace('call void @a','call void @b'),1,1,'+ call void @b')
elif case == 'memory':
    check(mem,mem.replace('i64 1','i64 2').replace('load ','load volatile ').replace('store ','store volatile '),3,3,'i64 2','load volatile','store volatile')
elif case == 'invalid':
    assert 'error' in run(base,'invalid IR',fail=True)
elif case == 'large':
    n=20000
    body=''.join(f'%x{i} = add i32 %a, 1\n' for i in range(n))
    a='define void @f(i32 %a){\n'+body+'ret void }'
    t=perf_counter()
    check(a,a.replace('%x10000 = add i32 %a, 1','%x10000 = add i32 %a, 2'),1,1,'+ %v10000 = add')
    print(n, 'adds/side, seconds',round(perf_counter()-t,3))
elif case == 'repeat':
    outputs=[run(phi,phi.replace('[2,','[4,')) for _ in range(8)]
    assert len(set(outputs))==1 and outputs[0]
elif case == 'context':
    assert 'mul' not in run(base,changed,'--context','0')
elif case == 'bitcode':
    path=work/'input.bc'
    sp.check_call(['llvm-as',root/'examples/constant/before.ll','-o',path])
    check(base,path,0,0)
elif case == 'module':
    a='@g = global i32 1\ndeclare i32 @callee(i32)\n'
    check(a,a.replace('1','2').replace('(i32)','(i64)'),2,2,'@@ module @@','+ @g','+ declare')
elif case == 'atomic':
    check(mem,mem.replace('load i32, ptr %g, align 4','load atomic i32, ptr %g acquire, align 8'),1,1,'acquire, align 8')
elif case == 'metadata':
    a=mem.replace('%g, align 4','%g, align 4, !range !4')+'\n!4 = !{i32 0, i32 10}'
    check(a,a.replace('!4','!9'),0,0)
    check(a,a.replace('10','11'),1,1,'!range !{i32 0, i32 11}')
elif case == 'opt':
    for level in ('O1','O2','O3'):
        assert 'O0' in run(base,base,'--opt-level',level,fail=True)
elif case == 'rename':
    check(mem,mem.replace('@f','@renamed'),1,1,'+ define void @renamed')
elif case == 'flags':
    check(base,base.replace('add','add nsw'),1,1,'add nsw')
elif case == 'move':
    a=simple.replace('%x =','%y = sub i32 %b, 2\n %x =')
    b=simple.replace('ret','%y = sub i32 %b, 2\n ret')
    check(a,b,1,1,'sub i32')
elif case == 'blocks':
    a='define void @f(){br label %exit\nexit: ret void}'
    b=a.replace('exit:', 'middle: br label %exit\nexit:').replace('br label %exit','br label %middle',1)
    check(a,b,1,2,'new_bb')
    check(b,a,2,1,'old_bb')
elif case == 'anonymous':
    a='@0 = global i32 1\n@1 = global i32 2\ndefine void @2(){ret void}'
    check(a,a,0,0)
    check(a,a.replace('32 1','32 3'),1,1,'+ @0 = global i32 3')
elif case == 'call_attr':
    a='declare void @g()\ndefine void @f(){ call void @g() nounwind\n ret void }'
    check(a,a.replace('nounwind','noreturn'),1,1,'{ noreturn }')
elif case == 'linkage':
    check(simple,simple.replace('define','define internal fastcc'),1,1,'internal fastcc')
elif case == 'unused_blocks':
    a='define void @f(){ret void\nx: unreachable\ny: unreachable}'
    check(a,a.replace('x:', 'z:'),0,0)
elif case == 'moved_def':
    a='define i32 @f(i32 %a){ %x = sub i32 %a, 5\n %y = add i32 %a, 2\n %z = mul i32 %x, %y\n ret i32 %z }'
    b=a.replace('%x = sub i32 %a, 5\n %y = add i32 %a, 2','%y = add i32 %a, 2\n %x = sub i32 %a, 5')
    check(a,b,1,1,'  %v2 = mul i32 %v0, %v1')
elif case == 'ambiguity':
    a=mem+mem.replace('@f','@g')
    check(a,a.replace('@f','@x').replace('@g','@y'),10,10,'+ define void @x','- define void @g')
elif case == 'two_edits':
    check(base,changed.replace('mul','sub'),2,2,'+ %v1 = sub','  ret i32 %v1')
elif case == 'invalid_cfg':
    assert 'PHINode' in run(phi,phi.replace(', [2, %right]',''),fail=True)
elif case == 'output':
    dest=work/'out.patchir'
    assert run(base,changed,'--output',dest)==''
    assert dest.read_text()==run(base,changed)
    assert 'aliases' in run(base,changed,'--output',work/'before.ll',fail=True)
    assert (work/'before.ll').read_text()==base
elif case == 'named_metadata':
    a='!custom = !{!0}\n!0 = distinct !{!0, i32 1}'
    check(a,a.replace('!0','!13'),0,0)
    check(a,a.replace('i32 1','i32 3'),1,1,'i32 3')
elif case == 'clang_o0':
    src=work/'calc.c'
    paths=[work/'a.ll',work/'b.ll']
    for value,path in zip([10,20],paths):
        src.write_text('int calc(int a,int b){if(a<b)a+='+str(value)+';else b+=5;return a*b;}')
        sp.check_call(['clang','-S','-emit-llvm','-O0','-g',src,'-o',path])
    check(*paths,1,1,'add nsw','  store i32')
elif case == 'missing':
    assert 'error' in run(work/'missing.ll',base,fail=True)
elif case == 'examples':
    for folder in (root/'examples').iterdir():
        expected=(folder/'result.patchir').read_text()
        assert bool(expected)==(folder.name!='phi')
        assert run(folder/'before.ll',folder/'after.ll')==expected
else:
    raise ValueError(case)
