from pathlib import Path
import sys
# Large captures are not in the repository. Record your own to run this check.
missing=[f for f in ['depth.txt'] if not Path(f).exists()]
if missing:
    print('SKIPPED test_ledger.py: missing',*missing)
    sys.exit(0)
import ledger, subprocess, tempfile, json
from pathlib import Path
with tempfile.TemporaryDirectory() as temp:
    db=Path(temp)/'audit.db'
    assert json.loads(ledger.archive('depth.txt',db,False))['flat']
    stress=ledger.archive('depth.txt',db,True)
    assert ledger.archive('depth.txt',db,True)==stress
    report=json.loads(stress)
    assert not report['flat'] and '71' in report['open_orders']
data=Path('depth.txt').read_bytes()
r=subprocess.run(['./maker','--journal','--stress'],input=data,capture_output=True,check=True)
for corrupt in (r.stderr.replace(b'HEDGE 1 ',b'HEDGE 2 ',1),r.stderr.replace(b'FILL 1 0.001 ',b'FILL 1 0.002 ',1)):
    try:ledger.verify(data,corrupt,r.stdout)
    except ValueError:pass
    else:raise AssertionError('bad ledger accepted')
print('ledger tests passed')
