import subprocess
def run(data):
    return subprocess.run(['./core','--paper'],input=data,text=True,capture_output=True)
def row(t,i,p):
    return f'{t} {i} {p-1} {p+1} 1 1\n'
base=''.join(row(t,i,50000) for t in range(1,5100001,100000) for i in range(3))
for side in [-1,1]:
    p=50000+side*150
    signal=base+row(5100001,0,p)+row(5100002,1,p)
    r=run(signal+row(5106000,2,50000))
    assert r.returncode==0 and f'5106000,{side},' in r.stdout,r
    assert 'fills=0' in run(signal+row(5700000,2,50000)).stderr
    assert 'fills=0' in run(signal+row(5106000,2,p)).stderr
assert run(base+row(1,0,1)).returncode==1
assert run('1 2 100 90 1 1').returncode==1
assert 'fills=0' in run(signal+row(5106000,0,p)).stderr
assert 'fills=0' in run(signal+row(5126000,2,50000)).stderr
assert 'fills=0' in run(signal+'5106000 2 49999 50001 1 0.00001\n').stderr
seq=base
for i in range(7):
    t=5100001+i*110000
    seq+=row(t,0,50150)+row(t+1,1,50150)+row(t+6000,2,50000)
assert 'fills=3 lots=3' in run(seq).stderr
assert 'halted=1' in run(seq+row(6000000,2,45000)).stderr
assert 'fills=0' in subprocess.run(['./core'],input=seq,text=True,capture_output=True).stderr
for bad in ['1 3 1 2 1 1','1 0 1 2 1 1 extra','1 0 1 2 1','1 0 nan 2 1 1']:
    assert run(bad).returncode==1
import tempfile, sqlite3, audit
from pathlib import Path
with tempfile.TemporaryDirectory() as tmp:
    src=Path(tmp)/'data'
    db=Path(tmp)/'archive'
    src.write_text(seq)
    assert audit.reconcile(src,db)==audit.reconcile(src,db)
    with sqlite3.connect(db) as c:
        assert c.execute('SELECT COUNT(*) FROM runs').fetchone()==(1,)
        c.execute("UPDATE runs SET summary='modified'")
    try:
        audit.reconcile(src,db)
    except ValueError:
        pass
    else:
        raise AssertionError('undetected archive difference')
print('paper and archive tests passed')
