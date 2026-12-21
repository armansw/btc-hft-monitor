from bisect import bisect_left
from subprocess import run
import sys
from pathlib import Path
data=Path(sys.argv[1]).read_bytes()
books=[]
depth=0
for line in data.splitlines():
    x=line.split()
    if x[1]==b'L':
        n=int(x[3])
        depth+=n>1
        books.append((int(x[0]),(float(x[4])+float(x[5+2*n]))/2))
print('multilevel',depth,'touch only',len(books)-depth)
for args in ([],['--stress']):
    r=run(['./maker']+args,input=data,capture_output=True,check=True)
    print(args or ['default'],r.stdout.decode().strip())
    marks=[]
    for row in r.stderr.splitlines():
        t,d,p,q=map(float,row.split())
        i=bisect_left(books,(t+250000,))
        if i<len(books) and books[i][0]<=t+500000:
            marks.append(d*(books[i][1]-p)/p*10000)
    print('labeled fills',len(marks),'mean gross markout bp',sum(marks)/len(marks) if marks else 'NA')
