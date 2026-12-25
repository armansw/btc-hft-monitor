"""Paper test of one frozen rule: quote 100 bp wide on newly listed coins. No orders, no keys, no real money.

    python3 mm/listing_paper.py          catch up to the newest published day and print the score

Rule, frozen on 2026-12-25 (do not tune it, a changed rule is a new test):
  * Every USDT perpetual on Binance whose first day in the archive is 2026-12-26 or later. No stocks, indexes or stablecoins.
  * Its first two calendar days (UTC), each on its own: start flat, close at the touch at midnight.
  * A bid 100 bp below and an ask 100 bp above the middle, $60 each, at most $180 of position, moved when 10 bp off, 50 ms order latency.
  * Main result: maker fee 0, taker 2 bp, what the largest firms pay. Beside it: base fees of 2 and 5 bp.

The trades are real and come from data.binance.vision, which publishes a day on the next morning. They go through this
repository's own simulator. Binance publishes no order book for them, so the touch is the last price paid by a buyer and by a
seller, and an order fills only when a trade goes THROUGH its price. The simulator is checked against a known day before each use.

paper/listings.csv is append-only: a recorded day is never simulated again. A new ticker waits, by name, until it has a line in
paper/labels.csv (symbol,kind,since). Its result is not computed before that, so nobody can label by profit.
"""
import argparse, csv, datetime as dt, io, json, pathlib, re, struct, subprocess, tempfile, zipfile
import numpy as np
import pyarrow.csv as pc
import crowd_paper as cp
from import_binance import grid, merge, pack

HERE = pathlib.Path(__file__).parent
START, NEED, DAYS, MAX_LOSS = dt.date(2026, 12, 26), 40, 365, 500
DAY = cp.DAY
RULE = dict(venue='binance', symbols='all', exclude='', min_day_usd=0, max_symbols=1, ref='none', quote_usd=60, max_pos_usd=180,
            max_gross_usd=3000, max_net_usd=100000, max_loss_usd=1000, min_edge_bp=100, vol_mult=0, horizon_s=5, min_spread_bp=0,
            max_sigma_bp=200, tol_bp=10, stale_ms=5000, request_budget=1000000000, orders_per_min=1000, bench_fills=0, rtt_ms=50,
            skew=0, net_skew=0)
FEES = {'vip': dict(maker_bp=0, taker_bp=2), 'base': dict(maker_bp=2, taker_bp=5)}
KNOWN = ('NILUSDT', dt.date(2025, 3, 24), 37.673048295, 1199.19051, 20)  # from the study of 2026-12-23: net, volume, fills
COLS = ['symbol', 'day', 'listed', 'trades', 'fills', 'volume', 'net', 'base_volume', 'base_net', 'recorded']


def first_day(sym):
    """First day in the archive, or None if it holds no candles."""
    x = cp.get(cp.LIST + f'{sym}/15m/&max-keys=1')
    m = re.search(r'-15m-(\d{4}-\d\d-\d\d)\.zip', (x or b'').decode())
    return m and m[1]


def capture(raw, sym, out):
    """Turn a day of trades into a capture whose touch is the last buyer's and seller's price. Returns the number of trades."""
    with zipfile.ZipFile(io.BytesIO(raw)) as z, z.open(z.namelist()[0]) as f:
        T = pc.read_csv(f, convert_options=pc.ConvertOptions(include_columns=['price', 'quantity', 'transact_time', 'is_buyer_maker']))
    p, q, t, maker = (T[c].to_numpy() for c in ('price', 'quantity', 'transact_time', 'is_buyer_maker'))
    buy, t = ~maker.astype(bool), np.maximum.accumulate(t) * 1000
    tick, i = grid(p[:200000]), np.arange(len(p))
    la, lb = (np.maximum.accumulate(np.where(x, i, -1)) for x in (buy, ~buy))
    a, b, crossed = p[la], p[lb], p[la] <= p[lb]
    a, b = np.where(crossed & ~buy, b + tick, a), np.where(crossed & buy, a - tick, b)
    keep = (la >= 0) & (lb >= 0) & np.append(t[1:] != t[:-1], True)
    big = np.full(keep.sum(), 1e12)  # an endless queue: only a trade through our price fills us
    head = json.dumps([dict(name=sym, ref='', asset=0, sz_dec=0, day_usd=float((p * q).sum()), tick=tick, lot=grid(q), min_usd=5.0)]).encode()
    with open(out, 'wb') as f:
        f.write(b'MMREC1\n' + struct.pack('<I', len(head)) + head)
        merge([pack(2, 0, t[keep], t[keep], 0, 1, 1, b[keep], big, a[keep], big),
               pack(3, 0, t, t, np.where(buy, 1, -1), 1, 0, p, q)]).tofile(f)
    return len(p)


def simulate(sym, day):
    """{fees: backtest result} plus the number of trades, or None while the day is not published."""
    raw = cp.get(cp.URL + f'daily/aggTrades/{sym}/{sym}-aggTrades-{day}.zip')
    if raw is None: return None
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        out = {'trades': capture(raw, sym, d / 'x.mmr')}
        for k, fee in FEES.items():
            (d / 'c.json').write_text(json.dumps(RULE | fee))
            r = subprocess.run([HERE / 'mm', 'backtest', d / 'x.mmr', '--config', d / 'c.json', '--alpha', 'none', '--json', d / k],
                               capture_output=True, text=True)
            if r.returncode or not (d / k).exists(): raise SystemExit(f'{sym} {day}: backtest failed: {r.stderr[-300:]}')
            out[k] = json.loads((d / k).read_text())
    return out


def self_check():
    """A changed simulator would silently be a changed test."""
    s, d, net, vol, fills = KNOWN
    r = (simulate(s, d) or {}).get('vip')
    if not r: raise SystemExit('the reference day is no longer in the archive')
    if abs(r['pnl_liquidated_usd'] - net) > 1e-3 or abs(r['volume_usd'] - vol) > 1e-3 or r['fills'] != fills:
        raise SystemExit(f'the simulator gives {r["pnl_liquidated_usd"]:.4f} on the reference day instead of {net:.4f}. Nothing recorded.')


def score(rows, pre=''):
    """Per coin, over coins with both days recorded, in order of listing."""
    by = {}
    for r in rows: by.setdefault(r['symbol'], []).append(r)
    done = sorted((v for v in by.values() if len(v) == 2), key=lambda v: (v[0]['listed'], v[0]['symbol']))
    x = np.array([sum(float(r[pre + 'net']) for r in v) for v in done])
    vol = sum(float(r[pre + 'volume']) for v in done for r in v)
    month = np.array([v[0]['listed'][:7] for v in done])
    eq = np.append(0, np.cumsum(x))
    s = dict(coins=len(x), net=float(x.sum()), bp=1e4 * float(x.sum()) / vol if vol else 0., dd=float((np.maximum.accumulate(eq) - eq).max()),
             t=0., t_month=0., rest=float(np.sort(x)[:-3].sum()))
    if len(x) > 1 and x.std() > 0:
        s['t'] = float(x.mean() / x.std(ddof=1) * len(x) ** .5)
        c = np.array([(x[month == m] - x.mean()).sum() for m in np.unique(month)])
        if (c ** 2).sum() > 1e-9: s['t_month'] = float(x.sum() / (c ** 2).sum() ** .5)
    return s


def verdict(rows, pending, today):
    """Decided once, on the coins listed up to a cutoff that does not depend on when this runs or on how they did.
    pending: listing days of tickers that lack a label or a result."""
    listed = sorted({r['symbol']: r['listed'] for r in rows}.values())
    cut = max(listed[NEED - 1], str(START + (DAYS - 1) * DAY)) if len(listed) >= NEED else None
    over = cut and str(today - 4 * DAY) >= cut and not any(d <= cut for d in pending)
    s = score([r for r in rows if not over or r['listed'] <= cut])
    if s['dd'] > MAX_LOSS: return f'FAILED, drawdown over ${MAX_LOSS}'
    if not over: return f'open. Decided once, after {DAYS} days and {NEED} coins, whichever is later'
    ok = s['net'] > 0 and s['t'] > 2 and s['t_month'] > 2 and s['rest'] > 0
    return f'{"PASSED" if ok else "FAILED"} on the {s["coins"]} coins listed up to {cut}: t by coin {s["t"]:+.2f}, by month {s["t_month"]:+.2f}, without the best three ${s["rest"]:+.0f}'


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--dir', type=pathlib.Path, default=HERE / 'paper')
    p.add_argument('--start', type=dt.date.fromisoformat, default=START, help='another start is a replay: give it its own --dir')
    p.add_argument('--end', type=dt.date.fromisoformat, help='last listing day to use, for replays')
    a = p.parse_args()
    if (a.start != START or a.end) and a.dir == HERE / 'paper': p.error('a replay needs its own --dir')
    a.dir.mkdir(parents=True, exist_ok=True)
    labels = {r['symbol']: r['kind'] for r in csv.DictReader(open(HERE / 'paper' / 'labels.csv'))}
    arc = cp.Archive(HERE / 'paper' / 'cache')
    now = dt.datetime.now(dt.UTC)
    seen = arc.dir / 'first.json'  # a first day never changes
    first = json.loads(seen.read_text()) if seen.exists() else {}
    todo = [s for s in sorted(set(arc.symbols())) if s not in first]
    first |= {s: d for s, d in zip(todo, cp.pmap(first_day, todo)) if d}
    seen.write_text(json.dumps(first))
    new = sorted((d, s) for s, d in first.items() if str(a.start) <= d <= str(a.end or dt.date.max))
    waiting = [s for d, s in new if s not in labels]
    if waiting: print('no label yet, not simulated:', ' '.join(waiting))

    f = a.dir / 'listings.csv'
    rows = list(csv.DictReader(open(f))) if f.exists() else []
    have = {(r['symbol'], r['day']) for r in rows}
    jobs = [(s, d, dt.date.fromisoformat(d) + k * DAY) for d, s in new if labels.get(s) == 'coin' for k in (0, 1)]
    jobs = [j for j in jobs if (j[0], str(j[2])) not in have and j[2] < now.date()]
    if jobs: self_check()
    for s, d, day in jobs:
        r = simulate(s, day)
        if r is None: print(f'{s} {day}: trades not published yet'); continue
        v, b = r['vip'], r['base']
        row = dict(symbol=s, day=str(day), listed=d, trades=r['trades'], fills=v['fills'], volume=f'{v["volume_usd"]:.2f}', net=f'{v["pnl_liquidated_usd"]:.4f}',
                   base_volume=f'{b["volume_usd"]:.2f}', base_net=f'{b["pnl_liquidated_usd"]:.4f}', recorded=f'{now:%Y-%m-%dT%H:%MZ}')
        head = not f.exists()
        with open(f, 'a') as o:
            if head: o.write(','.join(COLS) + '\n')
            o.write(','.join(str(row[c]) for c in COLS) + '\n')
        rows.append({c: str(row[c]) for c in COLS})
        print(f'{s} {day}: {v["fills"]} fills, net ${v["pnl_liquidated_usd"]:+.2f}')

    print(f'{len(new)} new tickers since {a.start}, {sum(labels.get(s) == "coin" for _, s in new)} of them coins')
    for lab, pre in (('zero maker fee', ''), ('base fees', 'base_')):
        s = score(rows, pre)
        if not s['coins']: print(f'{lab:14s} no finished coin yet'); continue
        print(f'{lab:14s} {s["coins"]} coins  net ${s["net"]:+.2f}  {s["bp"]:+.1f} bp  drawdown ${s["dd"]:.0f}  t by coin {s["t"]:+.2f}, by month {s["t_month"]:+.2f}')
    have = {(r['symbol'], r['day']) for r in rows}
    pending = [d for d, s in new if s not in labels or labels[s] == 'coin' and not {(s, d), (s, str(dt.date.fromisoformat(d) + DAY))} <= have]
    print('verdict:', verdict(rows, pending, now.date()))


if __name__ == '__main__':
    main()
