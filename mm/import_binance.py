"""Turn Binance's public futures archive into a capture, so alphas can be researched before recording anything.

    python3 mm/import_binance.py out.mmr --day 2024-03-20 --symbols BTC,LINK,CRV [--cache DIR]

Quotes and trades are real tick data from data.binance.vision. Binance stopped publishing top-of-book files after
2024-03-30, so newer days can only come from `mm collect`. The archive holds the touch only: `imb5` equals `imb1`,
and funding, premium and the reference gap are zero.

Arrival times are the venue's own publish times, including its delays in fast markets. Trades carry no publish
time and get the delay of the quote before them. Add your network and order latency through rtt_ms.
With --clock exchange they are the matching times instead. The publish delay differs from message to message, so on the
publish clock a trade and the quote it moved can lie milliseconds apart, a gap that punishes a very fast simulated
trader for nothing. rtt_ms must then also cover the publish delay (6 to 7 ms in January 2024).
Stamps are in milliseconds, so of several quotes published in one millisecond only the last is kept.
"""
import argparse, json, pathlib, struct, urllib.error, urllib.request, zipfile
import numpy as np
import pyarrow.csv as pc

URL = 'https://data.binance.vision/data/futures/um/daily/{k}/{s}/{s}-{k}-{d}.zip'


def fetch(kind, sym, day, cache, columns):
    p = cache / f'{sym}-{kind}-{day}.zip'
    if not p.exists():
        tmp = p.with_suffix('.part')
        try:
            urllib.request.urlretrieve(URL.format(k=kind, s=sym, d=day), tmp)
        except urllib.error.HTTPError as e:
            raise SystemExit(f'{sym} {kind} {day}: not in the archive (HTTP {e.code})')
        tmp.rename(p)
    with zipfile.ZipFile(p) as z, z.open(z.namelist()[0]) as f:
        t = pc.read_csv(f, convert_options=pc.ConvertOptions(include_columns=columns))
    return {c: t[c].to_numpy() for c in columns}


def grid(x):
    """Largest decimal step that all values sit on."""
    for k in range(-3, 9):
        n = np.round(x * 10.0 ** k)
        if np.all(n > 0) and np.all(np.abs(x * 10.0 ** k - n) < 1e-4):  # n > 0: tiny prices are not multiples of 1000
            return 10.0 ** -k
    raise SystemExit('no price grid')


def pack(head, sym, t, x, side, nb, na, *levels):
    """Fixed-size records for one event type. Layout: see record.hpp."""
    kind = np.dtype([('type', 'u1'), ('side', 'i1'), ('nb', 'u1'), ('na', 'u1'), ('sym', '<u2'), ('t', '<i8'), ('x', '<i8'),
                     ('v', '<f8', (len(levels),))])
    r = np.empty(len(t), kind)
    r['type'], r['side'], r['nb'], r['na'], r['sym'], r['t'], r['x'] = head, side, nb, na, sym, t, x
    for i, v in enumerate(levels):
        r['v'][:, i] = v
    return r


def merge(blocks):
    """Interleave by arrival time. At equal stamps trades come first: the trade is what moved the quote."""
    t = np.concatenate([b['t'] for b in blocks])
    rank = np.concatenate([np.full(len(b), k % 2 == 0) for k, b in enumerate(blocks)])
    order = np.lexsort((rank, t))
    size = np.concatenate([np.full(len(b), b.dtype.itemsize, np.int64) for b in blocks])
    ends = np.cumsum(size[order])
    pos = np.empty(len(t), np.int64)
    pos[order] = ends - size[order]
    out = np.empty(int(ends[-1]) if len(ends) else 0, 'u1')
    k = 0
    for b in blocks:
        at, raw = pos[k:k + len(b)], b.view('u1').reshape(len(b), b.dtype.itemsize)
        for c in range(raw.shape[1]):
            out[at + c] = raw[:, c]
        k += len(b)
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('out')
    p.add_argument('--day', required=True)
    p.add_argument('--symbols', required=True, help='BTC is worth including: it is the market factor')
    p.add_argument('--cache', type=pathlib.Path, default=pathlib.Path('archive'))
    p.add_argument('--clock', choices=['publish', 'exchange'], default='publish',
                   help='exchange: order events by when they happened. Needed to compare delays below 10 ms')
    a = p.parse_args()
    a.cache.mkdir(exist_ok=True)
    syms, blocks = [], []
    for i, name in enumerate(a.symbols.split(',')):
        s = name.upper().removesuffix('USDT') + 'USDT'
        q = fetch('bookTicker', s, a.day, a.cache, ['update_id', 'best_bid_price', 'best_bid_qty', 'best_ask_price', 'best_ask_qty',
                                                    'transaction_time', 'event_time'])
        tr = fetch('aggTrades', s, a.day, a.cache, ['price', 'quantity', 'transact_time', 'is_buyer_maker'])
        by = np.argsort(q.pop('update_id'), kind='stable')
        e = q['transaction_time' if a.clock == 'exchange' else 'event_time'][by]
        by = by[np.append(e[1:] != e[:-1], True)]
        by = by[(q['best_bid_price'][by] > 0) & (q['best_ask_price'][by] > 0)]  # before trading opens, sides are empty
        q = {k: v[by] for k, v in q.items()}
        x = np.maximum.accumulate(q['transaction_time']) * 1000
        t = x if a.clock == 'exchange' else np.maximum.accumulate(np.maximum(q['event_time'] * 1000, x))
        b = pack(2, i, t, x, 0, 1, 1, q['best_bid_price'], q['best_bid_qty'], q['best_ask_price'], q['best_ask_qty'])
        tx = np.maximum.accumulate(tr['transact_time']) * 1000
        j = np.maximum(np.searchsorted(x, tx, 'right') - 1, 0)
        tt = np.maximum.accumulate(tx + (t - x)[j])
        side = np.where(tr['is_buyer_maker'].astype(bool), -1, 1)
        c = pack(3, i, tt, tx, side, 1, 0, tr['price'], tr['quantity'])
        blocks += [b, c]
        usd = float((tr['price'] * tr['quantity']).sum())
        syms.append(dict(name=s, ref='', asset=0, sz_dec=0, day_usd=usd, tick=grid(q['best_bid_price'][::97]),
                         lot=grid(tr['quantity']), min_usd=5.0))
        print(f'{s}: {len(b)} quotes, {len(c)} trades, ${usd / 1e6:.0f}M, tick {syms[-1]["tick"]:g}, lot {syms[-1]["lot"]:g}', flush=True)
    head = json.dumps(syms).encode()
    lo, hi = min(b['t'][0] for b in blocks), max(b['t'][-1] for b in blocks)
    with open(a.out, 'xb') as f:
        f.write(b'MMREC1\n' + struct.pack('<I', len(head)) + head)
        for h in range(lo, hi + 1, 3600 * 10 ** 6):  # hour by hour, to keep memory small
            merge([b[slice(*np.searchsorted(b['t'], [h, h + 3600 * 10 ** 6]))] for b in blocks]).tofile(f)


if __name__ == '__main__':
    main()
