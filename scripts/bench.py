"""Measure a release binary on one long, repetitive block per input."""
import resource
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

with tempfile.TemporaryDirectory(dir='build') as tmp:
    a,b = (Path(tmp)/name for name in ('before.ll','after.ll'))
    n=20000
    body=''.join(f'%x{i} = add i32 %a, 1\n' for i in range(n))
    source='define void @f(i32 %a){\n'+body+'ret void }'
    a.write_text(source)
    b.write_text(source.replace('%x10000 = add i32 %a, 1','%x10000 = add i32 %a, 2'))
    times=[]
    for _ in range(5):
        start=time.perf_counter()
        run=subprocess.run(['build/patchir','diff','--before',a,'--after',b],
                           text=True,capture_output=True,check=True)
        times.append(time.perf_counter()-start)
        assert run.stdout.count('\n- ')==run.stdout.count('\n+ ')==1
        assert '+ %v10000 = add i32 %arg0, 2' in run.stdout
    print('seconds', [round(x,4) for x in times])
    print('median',round(statistics.median(times),4),'seconds, max RSS',
          resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss,'KiB (Linux)')
