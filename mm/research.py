"""Fit a linear alpha on captures and write a weights file the engine can load.

    python3 mm/research.py mm/alphas/mine.json day1.mmr day2.mmr [--horizon 5] [--features refgap,micro]

Only fit on training days. Judge the result with arena.py on days it has never seen.
"""
import argparse, json, pathlib, subprocess, tempfile
import numpy as np

MM = pathlib.Path(__file__).with_name('mm')
NAMES = 'imb1 imb5 micro ofi flow1 flow10 refgap ret1 ret10 btc1 btcref funding premium spread sigma'.split()
SIGNED = [n for n in NAMES if n not in ('spread', 'sigma')]


def load(path, horizon):
    """Rows of features with the mid move over the next `horizon` seconds, in bp."""
    with tempfile.TemporaryDirectory() as tmp:
        out = pathlib.Path(tmp) / 'f'
        subprocess.run([MM, 'features', path, out], check=True)
        a = np.fromfile(out).reshape(-1, 3 + len(NAMES))
    with open(path, 'rb') as f:
        n = int.from_bytes(f.read(11)[7:], 'little')
        names = [s['name'] for s in json.loads(f.read(n))]
    xs, ys, ts, ss = [], [], [], []
    for s in np.unique(a[:, 1]):
        r = a[a[:, 1] == s]
        j = np.searchsorted(r[:, 0], r[:, 0] + horizon)
        ok = j < len(r)
        ok[ok] &= r[j[ok], 0] - r[ok, 0] < horizon + 2  # no labels across gaps
        xs.append(r[ok, 3:])
        ys.append(1e4 * (r[j[ok], 2] / r[ok, 2] - 1))
        ts.append(r[ok, 0])
        ss += [names[int(s)]] * int(ok.sum())
    return np.vstack(xs), np.concatenate(ys), np.concatenate(ts), np.array(ss)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('out')
    p.add_argument('captures', nargs='+')
    p.add_argument('--horizon', type=float, default=5)
    p.add_argument('--features', default=','.join(SIGNED))
    p.add_argument('--per-symbol', action='store_true', help='one set of weights per coin. Needs more data, fits tick size effects')
    p.add_argument('--ridge', type=float, default=1e-3)
    a = p.parse_args()
    use = a.features.split(',')
    idx = [NAMES.index(n) for n in use]
    parts = [load(c, a.horizon) for c in a.captures]
    x = np.vstack([q[0] for q in parts])[:, idx]
    y = np.concatenate([q[1] for q in parts])
    t = np.concatenate([q[2] for q in parts])
    sym = np.concatenate([q[3] for q in parts])
    groups = {g: sym == g for g in dict.fromkeys(sym)} if a.per_symbol else {'all': np.ones(len(y), bool)}

    def fit(m):
        z, v = x[m], y[m]
        v = np.clip(v, *np.quantile(v, [.001, .999]))  # a few jumps must not decide the weights
        scale = z.std(0)
        scale[scale < 1e-12] = np.inf  # constant feature: weight 0
        z = z / scale
        return np.linalg.solve(z.T @ z + a.ridge * m.sum() * np.eye(len(use)), z.T @ v) / scale

    # Last 30% of time held out, with an embargo so labels do not overlap. A diagnostic, not the gate.
    cut = np.quantile(t, .7)
    pred = np.zeros(len(y))
    for g in groups.values():
        pred[g] = x[g] @ fit(g & (t < cut - a.horizon))
    for name, g in [*groups.items(), *([('all', np.ones(len(y), bool))] if a.per_symbol else [])]:
        m = g & (t >= cut)
        p, v = pred[m], y[m]
        ic = float(np.corrcoef(p, v)[0, 1]) if len(p) > 2 and p.std() else 0.0
        print(f'{name}: {len(p)} held-out rows, held-out correlation {ic:.4f}, R2 {1 - np.mean((v - p) ** 2) / np.mean(v ** 2):.5f}')
        for lo in (1, 2, 3):
            k = abs(p) > lo
            print(f'  |prediction| > {lo} bp: {k.mean():.2%} of rows, realized move in its direction '
                  f'{np.mean(np.sign(p[k]) * v[k]) if k.any() else 0:.3f} bp')
    w = {n: dict(zip(use, map(float, fit(g)))) for n, g in groups.items()}
    json.dump(dict(horizon_s=a.horizon, clip_bp=10, coef={} if a.per_symbol else w['all'], **(dict(per_symbol=w) if a.per_symbol else {}),
                   trained_on=[pathlib.Path(c).name for c in a.captures]), open(a.out, 'w'), indent=1)


if __name__ == '__main__':
    main()
