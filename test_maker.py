from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory
exe=Path('maker').resolve()
base='1 B 49999 50001 1 1\n2 L 100 1 49999 .001 1 50001 .001\n'
trade='12000 T 101 A 49999 .0015 1\n'
hedge='23000 B 49999 50001 1 1\n'
def test(data,expected=0,stress=True,stop=False):
    with TemporaryDirectory() as tmp:
        if stop: Path(tmp,'STOP').touch()
        r=run([exe]+(['--stress'] if stress else []),input=data,text=True,capture_output=True,cwd=tmp)
    assert r.returncode==expected,r
    return dict(x.split('=') for x in r.stdout.split())
assert test(base+trade+hedge,stress=False)['quotes']=='0'
assert test(base+trade+hedge)['spot']=='-0.0005'
assert test(base+trade.replace(' A 49999',' B 50001')+hedge)['spot']=='0.0005'
assert test(base+trade,3)['pending']=='1'
assert test(base+trade.replace('12000','9000'))['fills']=='0'
assert test(base+trade.replace('.0015','.001'))['fills']=='0'
assert test(base+trade+hedge,3,stop=True)['quotes']=='0'
test(base+trade+trade,1)
test(base.replace('49999 .001','50002 .001'),1)
test(base+trade+hedge.replace('23000','600000'),3)
print('maker tests passed')
