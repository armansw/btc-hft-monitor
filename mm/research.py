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
    xs, ys, ts = [], [], []
    for s in np.unique(a[:, 1]):
        r = a[a[:, 1] == s]
        j = np.searchsorted(r[:, 0], r[:, 0] + horizon)
        ok = j < len(r)
        ok[ok] &= r[j[ok], 0] - r[ok, 0] < horizon + 2  # no labels across gaps
        xs.append(r[ok, 3:])
        ys.append(1e4 * (r[j[ok], 2] / r[ok, 2] - 1))
        ts.append(r[ok, 0])
    return np.vstack(xs), np.concatenate(ys), np.concatenate(ts)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('out')
    p.add_argument('captures', nargs='+')
    p.add_argument('--horizon', type=float, default=5)
    p.add_argument('--features', default=','.join(SIGNED))
    p.add_argument('--ridge', type=float, default=1e-3)
    a = p.parse_args()
    use = a.features.split(',')
    idx = [NAMES.index(n) for n in use]
    parts = [load(c, a.horizon) for c in a.captures]
    x = np.vstack([q[0] for q in parts])[:, idx]
    y = np.concatenate([q[1] for q in parts])
    t = np.concatenate([q[2] for q in parts])
    y = np.clip(y, *np.quantile(y, [.001, .999]))  # a few jumps must not decide the weights
    scale = x.std(0)
    scale[scale == 0] = np.inf  # constant feature: weight 0

    def fit(m):
        z = x[m] / scale
        return np.linalg.solve(z.T @ z + a.ridge * m.sum() * np.eye(len(use)), z.T @ y[m]) / scale

    # Last 30% of time held out, with an embargo so labels do not overlap. A diagnostic, not the gate.
    cut = np.quantile(t, .7)
    b = fit(t < cut - a.horizon)
    m = t >= cut
    pred = x[m] @ b
    ic = float(np.corrcoef(pred, y[m])[0, 1]) if pred.std() else 0.0
    print(f'{len(y)} rows, held-out correlation {ic:.4f}, R2 {1 - np.mean((y[m] - pred) ** 2) / np.mean(y[m] ** 2):.5f}')
    for lo in (1, 2, 3):
        k = abs(pred) > lo
        print(f'  |prediction| > {lo} bp: {k.mean():.2%} of rows, realized move in its direction '
              f'{np.mean(np.sign(pred[k]) * y[m][k]) if k.any() else 0:.3f} bp')
    w = fit(np.ones(len(y), bool))
    for n, v, s in sorted(zip(use, w, scale), key=lambda q: -abs(q[1] * q[2] if np.isfinite(q[2]) else 0)):
        print(f'  {n:8s} {v:+.5f}')
    json.dump(dict(horizon_s=a.horizon, clip_bp=10, coef=dict(zip(use, map(float, w))),
                   trained_on=[pathlib.Path(c).name for c in a.captures]), open(a.out, 'w'), indent=1)


if __name__ == '__main__':
    main()
