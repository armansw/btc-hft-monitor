from pathlib import Path
import sys
# Large captures are not in the repository. Record your own to run this check.
missing=[f for f in ['sample.txt', 'native.txt'] if not Path(f).exists()]
if missing:
    print('SKIPPED test_flow.py: missing',*missing)
    sys.exit(0)
import numpy as np
import subprocess
from study import forward, train
h=np.array([[100,2,10,11,1,1],[200,2,11,12,1,1]])
q,ok=forward(h,np.array([99,100,101,201]))
assert list(q[:,0])==[100,100,200,200] and list(ok)==[True,True,True,False]
assert not forward(h,np.array([-100000]))[1][0]
def features(data):
    return subprocess.run(['./features'],input=data,check=True,capture_output=True).stdout
lines=open('native.txt','rb').readlines()
prefix=features(b''.join(lines[:3000]))
assert prefix and features(b''.join(lines)).startswith(prefix)
beta,n=train()
assert n>0 and np.isfinite(beta).all()
print('flow tests passed')
