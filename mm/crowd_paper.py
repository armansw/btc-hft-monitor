"""Paper test of one frozen rule: go against the crowd. No orders, no keys, no real money.

    python3 mm/crowd_paper.py            catch up to the newest published day and print the score

Rule, frozen on 2026-12-22 (do not tune it, a changed rule is a new test):
  * Universe: the 60 coins with the most volume over the past 30 days, listed for 30 days, no stocks or indexes.
  * Score: minus the log long/short ratio of all accounts, plus top traders' position ratio against that of the public.
  * Bet only on coins whose score is more than one standard deviation from the average. The others get one small equal weight
    that makes the book dollar-neutral. Gross at most 1.
  * Shrink the book when its last 30 days were wild (daily deviation above 2%).
  * Rebalance daily at 01:15 UTC. 4 bp per dollar traded. Funding included once Binance publishes it, monthly.

Everything comes from data.binance.vision, which publishes a day at about 11:00 UTC on the next. "On time" results assume the
same data was read from Binance's live API at 01:00. "One day late" positions are written down before their trade
time when this runs daily between 11:00 and 01:00 UTC.

paper/weights.csv is append-only: a recorded position is never recomputed. paper/results.csv is derived from it.
A new ticker is ignored until it has a line in paper/labels.csv (symbol,kind,since). It has 30 days to get one.
"""
import argparse, csv, datetime as dt, io, json, pathlib, re, time, urllib.error, urllib.request, zipfile
from concurrent.futures import ThreadPoolExecutor
import numpy as np

URL = 'https://data.binance.vision/data/futures/um/'
LIST = 'https://s3-ap-northeast-1.amazonaws.com/data.binance.vision?delimiter=/&prefix=data/futures/um/daily/klines/'
START, TOP, COST = dt.date(2026, 12, 23), 60, 4e-4
DAY = dt.timedelta(1)


def get(url):
    """Body, or None if the archive does not have it. Anything else is an error, never an empty answer."""
    for i in range(6):
        try:
            return urllib.request.urlopen(url, timeout=30).read()
        except urllib.error.HTTPError as e:
            if e.code == 404: return None
            err = e
        except OSError as e: err = e
        time.sleep(1 + i)
    raise SystemExit(f'{url}: {err}')


def rows(path):
    raw = get(URL + path)
    if raw is None: return None
    with zipfile.ZipFile(io.BytesIO(raw)) as z:
        r = list(csv.reader(io.TextIOWrapper(z.open(z.namelist()[0]))))
    return r[1:] if r and r[0] and r[0][0][:1].isalpha() else r


def pmap(f, xs):
    with ThreadPoolExecutor(48) as p: return list(p.map(f, xs))


class Archive:
    """Finished days only. Each day and kind is one cache file."""
    def __init__(self, cache):
        self.dir = cache
        cache.mkdir(parents=True, exist_ok=True)

    def newest(self, today):
        for k in range(1, 8):
            d = today - k * DAY
            if all(get(URL + f'daily/{p}-{d}.zip') for p in ('klines/BTCUSDT/15m/BTCUSDT-15m', 'metrics/BTCUSDT/BTCUSDT-metrics')): return d
        raise SystemExit('nothing published in the last week')

    def symbols(self):
        out, mark = [], ''
        while True:
            x = get(LIST + (f'&marker={mark}' if mark else '')).decode()
            out += re.findall(r'<Prefix>[^<]*/klines/([^/<]+)/</Prefix>', x)
            if '<IsTruncated>true' not in x: return [s for s in out if s.isascii() and s.endswith('USDT') and '_' not in s]
            mark = re.findall(r'<NextMarker>([^<]+)', x)[0]

    def cached(self, name, keys, f):
        p = self.dir / (name + '.json')
        have = json.loads(p.read_text()) if p.exists() else {}
        todo = [k for k in keys if k not in have]
        if todo:
            have.update(zip(todo, pmap(f, todo)))
            tmp = p.with_suffix('.part'); tmp.write_text(json.dumps(have)); tmp.replace(p)
        return have

    def volumes(self, day, syms):
        """Quote volume by symbol. Whole past months come from one file each."""
        def month(s):
            r = rows(f'monthly/klines/{s}/1d/{s}-1d-{day:%Y-%m}.zip')
            return None if r is None else {str(dt.datetime.fromtimestamp(int(x[0]) / 1000, dt.UTC).date()): float(x[7]) for x in r}
        if get(URL + f'monthly/klines/BTCUSDT/1d/BTCUSDT-1d-{day:%Y-%m}.zip'):
            return {s: (v or {}).get(str(day)) for s, v in self.cached(f'volume-{day:%Y-%m}', syms, month).items()}
        def one(s):
            r = rows(f'daily/klines/{s}/1d/{s}-1d-{day}.zip')
            return float(r[0][7]) if r else None
        return self.cached(f'volume-{day}', syms, one)

    def prices(self, day, syms):
        """Close of the 01:00 candle."""
        t = int(dt.datetime(day.year, day.month, day.day, 1, tzinfo=dt.UTC).timestamp() * 1000)
        def one(s): return next((float(x[4]) for x in rows(f'daily/klines/{s}/15m/{s}-15m-{day}.zip') or [] if int(x[0]) == t), None)
        return self.cached(f'price-{day}', syms, one)

    def crowd(self, day, syms):
        """Last [top traders' position ratio, public account ratio] of the day. Rows are not in time order."""
        def one(s):
            r = [x for x in rows(f'daily/metrics/{s}/{s}-metrics-{day}.zip') or [] if x[0][:10] == str(day)]
            x = max(r, default=None)
            return [float(v) if v and float(v) > 0 else None for v in (x[5], x[6])] if x and x[0][11:16] >= '23:30' else [None, None]
        return self.cached(f'crowd-{day}', syms, one)

    def funding(self, month, syms):
        """[[time, rate], ...] by symbol, or None while the month is not published."""
        if get(URL + f'monthly/fundingRate/BTCUSDT/BTCUSDT-fundingRate-{month}.zip') is None: return None
        def one(s): return [[int(x[0]), float(x[2])] for x in rows(f'monthly/fundingRate/{s}/{s}-fundingRate-{month}.zip') or []]
        return self.cached(f'funding-{month}', syms, one)


def zscore(x):
    ok = np.isfinite(x)
    if ok.sum() < 2 or x[ok].std() == 0: return np.zeros(len(x))
    return np.where(ok, np.clip((x - x[ok].mean()) / x[ok].std(), -3, 3), 0)


def neutral(x):
    x = x - x.mean()
    g = np.abs(x).sum()
    return x / g if g > 0 else x


def book(crowd):
    """Unscaled positions of one day from rows [top traders' ratio, public ratio]. NaN: unknown."""
    top, pub = np.log(np.asarray(crowd, float)).T
    s = zscore(neutral(zscore(-pub)) + neutral(zscore(top - pub)))
    return neutral(np.where(np.abs(s) > 1, s, 0))


def calm(past):
    return min(1., .02 / max(float(np.std(past)), 1e-6))


def universe(vols, coins):
    """vols: 31 daily dicts, oldest first. The oldest only proves that the coin was already listed."""
    v = {s: sum(d.get(s) or 0 for d in vols[1:]) for s in coins if vols[0].get(s) is not None and vols[-1].get(s) is not None}
    return sorted((s for s in v if v[s] > 0), key=lambda s: -v[s])[:TOP]


class Study:
    def __init__(self, a, labels):
        self.a, self.labels, self.syms = a, labels, sorted(set(a.symbols()))
        self.vol, self.last, self.books = {}, {}, {}

    def book(self, d):
        if d not in self.books:
            for k in range(1, 32):
                if d - k * DAY not in self.vol: self.vol[d - k * DAY] = self.a.volumes(d - k * DAY, self.syms)
            coins = [s for s in self.syms if s in self.labels and self.labels[s][0] == 'coin' and self.labels[s][1] <= str(d)]
            u = universe([self.vol[d - k * DAY] for k in range(31, 0, -1)], coins)
            c = self.a.crowd(d - DAY, u)
            missing = sum(c[s][1] is None for s in u)
            if len(u) < TOP or missing > 6: raise SystemExit(f'{d}: {len(u)} coins, crowd data missing for {missing}. Try again later.')
            w = book([[np.nan if v is None else v for v in c[s]] for s in u])
            self.books[d] = {s: float(x) for s, x in zip(u, w) if x}
        return self.books[d]

    def price(self, d, syms):
        """A coin that stopped trading keeps its last price."""
        p = self.a.prices(d, syms)
        out = {}
        for s in syms:
            k, v = 0, p[s]
            while v is None and k < 10:
                k += 1
                v = self.a.prices(d - k * DAY, [s])[s]
            if v is None: raise SystemExit(f'{s}: no price on {d}')
            out[s] = v
        if sum(p[s] is None for s in syms) > max(2, len(syms) // 10): raise SystemExit(f'{d}: prices not fully published. Try again later.')
        return out

    def move(self, w, d):
        """Return of positions held from day d to the next."""
        a, b = self.price(d, sorted(w)), self.price(d + DAY, sorted(w))
        return sum(x * (b[s] / a[s] - 1) for s, x in w.items())

    def paid(self, w, d):
        """Funding paid from day d to the next, or None while unknown."""
        t = [int(dt.datetime(x.year, x.month, x.day, 1, 14, tzinfo=dt.UTC).timestamp() * 1000) for x in (d, d + DAY)]
        out = 0.
        for m in sorted({f'{x:%Y-%m}' for x in (d, d + DAY)}):
            f = self.a.funding(m, sorted(w))
            if f is None: return None
            out += sum(x * r for s, x in w.items() for when, r in f[s] if t[0] < when <= t[1])
        return out

    def weights(self, d):
        past = [self.move(self.book(d - k * DAY), d - k * DAY) for k in range(31, 1, -1)]  # the newest ends at yesterday's 01:15
        k = calm(past)
        return {s: k * x for s, x in self.book(d).items()}


def score(net):
    n = np.array(net)
    eq = np.cumsum(n)
    dd = float((np.maximum.accumulate(np.append(0, eq)) - np.append(0, eq)).max())
    t = float(n.mean() / n.std(ddof=1) * len(n) ** .5) if len(n) > 1 and n.std() > 0 else 0.
    return dict(days=len(n), total=float(n.sum()), dd=dd, t=t)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    here = pathlib.Path(__file__).parent / 'paper'
    p.add_argument('--dir', type=pathlib.Path, default=here)
    p.add_argument('--cache', type=pathlib.Path, default=here / 'cache')
    p.add_argument('--start', type=dt.date.fromisoformat, default=START, help='another start is a replay: give it its own --dir')
    p.add_argument('--end', type=dt.date.fromisoformat, help='last day to use, for replays')
    a = p.parse_args()
    if (a.start != START or a.end) and a.dir == here: p.error('a replay needs its own --dir')
    a.dir.mkdir(parents=True, exist_ok=True)
    labels = {r['symbol']: (r['kind'], r['since']) for r in csv.DictReader(open(here / 'labels.csv'))}
    arc = Archive(a.cache)
    now = dt.datetime.now(dt.UTC)
    last = min(arc.newest(now.date()), a.end or dt.date.max)
    st = Study(arc, labels)
    new = [s for s in st.syms if s not in labels]
    if new: print('no label yet, ignored:', ' '.join(new))

    f = a.dir / 'weights.csv'
    W = {}
    if f.exists():
        for r in csv.DictReader(open(f)): W.setdefault(dt.date.fromisoformat(r['day']), {})[r['symbol']] = float(r['weight'])
    d = max(W, default=a.start - DAY) + DAY
    while d <= last + DAY:  # positions of day d need files up to d-1
        w = st.weights(d)
        head = not f.exists()
        with open(f, 'a') as o:
            if head: o.write('day,symbol,weight,recorded\n')
            o.write(''.join(f'{d},{s},{x:.6f},{now:%Y-%m-%dT%H:%MZ}\n' for s, x in sorted(w.items())))
        W[d] = {s: round(x, 6) for s, x in w.items()}
        d += DAY

    out, prev = [], {}
    for d in sorted(W):
        w, cost = W[d], COST * sum(abs(W[d].get(s, 0) - prev.get(s, 0)) for s in {*W[d], *prev})
        r = dict(day=d, gross=sum(map(abs, w.values())), cost=cost)
        for name, k in (('on_time', d), ('late', d + DAY)):
            if k + DAY <= last:
                pay = st.paid(w, k)
                r[name], r[name + '_funding'] = st.move(w, k) - (pay or 0) - cost, 'pending' if pay is None else 'final'
        out.append(r)
        prev = w
    cols = ['day', 'gross', 'cost', 'on_time', 'on_time_funding', 'late', 'late_funding']
    tmp = a.dir / 'results.part'
    with open(tmp, 'w') as o:
        o.write(','.join(cols) + '\n')
        for r in out: o.write(','.join(f'{r[c]:.6f}' if isinstance(r.get(c), float) else str(r.get(c, '')) for c in cols) + '\n')
    tmp.replace(a.dir / 'results.csv')

    print(f'data to {last}, positions recorded to {max(W, default="-")}')
    for name, lab in (('on_time', 'on time'), ('late', 'one day late')):
        n = [r[name] for r in out if name in r]
        if not n: print(f'{lab:13s} no finished day yet'); continue
        s, wait = score(n), sum(r.get(name + '_funding') == 'pending' for r in out)
        print(f'{lab:13s} {s["days"]} days  net {100 * s["total"]:+.2f}%  drawdown {100 * s["dd"]:.1f}%  t {s["t"]:+.2f}' + (f'  (funding still missing for {wait} days)' if wait else ''))
        if name == 'on_time':
            print('verdict:', 'FAILED, drawdown over 40%' if s['dd'] > .4 else 'PASSED' if s['days'] >= 365 and s['t'] >= 2 and not wait
                  else 'open. Passes with t of 2 or more after at least 365 days, fails at a 40% drawdown')


if __name__ == '__main__':
    main()
