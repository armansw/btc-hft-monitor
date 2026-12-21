"""Independent, durable reconciliation of deterministic paper runs. No venue access."""
import csv, hashlib, io, sqlite3, subprocess, sys
from decimal import Decimal as D
from pathlib import Path

def reconcile(path,db):
    src=Path(path).read_bytes()
    run=hashlib.sha256(src).hexdigest()
    result=subprocess.run(['./core','--paper'],input=src,capture_output=True,check=True)
    summary=dict(x.split('=',1) for x in result.stderr.decode().split())
    rows=list(csv.DictReader(io.StringIO(result.stdout.decode())))
    cash=D(0)
    lots=0
    last=-100000
    for r in rows:
        t=int(r['us'])
        d=int(r['side'])
        px=D(r['price'])
        lots+=d
        if (d not in (-1,1) or t-last<75000 or px<=0 or abs(lots)>3
            or lots!=int(r['position_lots'])):
            raise ValueError('invalid fill sequence')
        cash-=D('.001')*px*(d+D('.0005'))
        last=t
    target=next(line.split() for line in reversed(src.splitlines()) if line.split()[1]==b'2')
    mark=D(target[2 if lots>0 else 3].decode())
    equity=cash+D('.001')*mark*(lots-abs(lots)*D('.0005'))
    if (lots!=int(summary['lots']) or len(rows)!=int(summary['fills'])
        or abs(equity-D(summary['equity']))>D('.000001')):
        raise ValueError('reconciliation failed')
    con=sqlite3.connect(db,isolation_level=None)
    try:
        con.execute('PRAGMA synchronous=FULL')
        con.execute('BEGIN IMMEDIATE')
        con.execute('CREATE TABLE IF NOT EXISTS runs(id TEXT PRIMARY KEY, fills BLOB, summary BLOB)')
        prior=con.execute('SELECT fills,summary FROM runs WHERE id=?',(run,)).fetchone()
        if prior and prior!=(result.stdout,result.stderr):
            raise ValueError('replay differs from archived result')
        con.execute('INSERT OR IGNORE INTO runs VALUES(?,?,?)',(run,result.stdout,result.stderr))
        con.commit()
        return run,summary
    finally:
        con.close()

if __name__=='__main__':
    print(reconcile(*sys.argv[1:]))
