"""Rank alphas on out-of-sample captures and decide whether one has earned real money.

    python3 mm/arena.py --config mm/config.json --alphas none mm/alphas/mine.json --data day3.mmr ... day9.mmr

Each capture is one session. An alpha passes only if all of this holds after fees and liquidation costs:
  * at least --min-days distinct UTC days and --min-fills fills
  * mean 5-minute PnL is positive at a significance level corrected for every alpha ever tried on
    this ledger (Bonferroni), with an error estimate robust to autocorrelation (Newey-West)
  * still profitable with twice the latency
  * most days are profitable, and it stays within the venue's request budget
The winner gets passport.json, which `mm live --mainnet` demands. The passport is bound to the exact
alpha file and config. Trying many variants raises the bar: that is the point.
"""
import argparse, concurrent.futures, hashlib, json, math, os, pathlib, statistics, subprocess, tempfile
import numpy as np

MM = pathlib.Path(__file__).with_name('mm')


def sha(path):
    return hashlib.sha256(b'none' if path == 'none' else pathlib.Path(path).read_bytes()).hexdigest()


def run(job):
    alpha, data, config, rtt = job
    with tempfile.TemporaryDirectory() as tmp:
        cfg, out = pathlib.Path(tmp) / 'c', pathlib.Path(tmp) / 'o'
        cfg.write_text(json.dumps(dict(config, rtt_ms=rtt)))
        subprocess.run([MM, 'backtest', data, '--alpha', alpha, '--config', cfg, '--json', out],
                       check=True, stdout=subprocess.DEVNULL)
        return json.loads(out.read_text())


def newey_west_t(x, lags=6):
    x = np.asarray(x)
    n = len(x)
    if n < 30 or not x.any():
        return 0.0
    e = x - x.mean()
    v = e @ e / n + 2 * sum((1 - k / (lags + 1)) * (e[k:] @ e[:-k]) / n for k in range(1, lags + 1))
    v = max(v, 0.25 * (e @ e / n))  # negative autocorrelation must not manufacture confidence
    return float(x.mean() / math.sqrt(v / n)) if v > 0 else 0.0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--config', required=True)
    p.add_argument('--alphas', nargs='+', required=True)
    p.add_argument('--data', nargs='+', required=True)
    p.add_argument('--ledger', default='arena-ledger.json')
    p.add_argument('--passport', default='passport.json')
    p.add_argument('--min-days', type=int, default=5)
    p.add_argument('--min-fills', type=int, default=500)
    p.add_argument('--level', type=float, default=.01, help='chance of passing a worthless alpha')
    a = p.parse_args()
    config = json.loads(pathlib.Path(a.config).read_text())
    rtt = float(config.get('rtt_ms', 600))
    for k in ('queue_credit', 'queue_front'):
        if float(config.get(k, 0)) > 0:
            raise SystemExit(k + ' must be 0 here: evidence needs the pessimistic queue')

    # Refuse to score a model on its own training data.
    for alpha in a.alphas:
        if alpha.endswith('.json'):
            seen = set(json.loads(pathlib.Path(alpha).read_text()).get('trained_on', []))
            if both := seen & {pathlib.Path(d).name for d in a.data}:
                raise SystemExit(f'{alpha} was trained on {sorted(both)}. Use unseen captures.')

    ledger = pathlib.Path(a.ledger)
    tried = set(json.loads(ledger.read_text())) if ledger.exists() else set()
    key = json.dumps(config, sort_keys=True)
    tried |= {hashlib.sha256((sha(x) + key).encode()).hexdigest() for x in a.alphas}
    ledger.write_text(json.dumps(sorted(tried)))
    need = statistics.NormalDist().inv_cdf(1 - a.level / len(tried))

    jobs = [(x, d, config, r) for x in a.alphas for d in a.data for r in (rtt, 2 * rtt)]
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        res = dict(zip([(j[0], j[1], j[3]) for j in jobs], pool.map(run, jobs)))

    rows = []
    for alpha in a.alphas:
        r = [res[alpha, d, rtt] for d in a.data]
        slow = [res[alpha, d, 2 * rtt] for d in a.data]
        inc = np.concatenate([np.diff([0] + x['curve']) for x in r])
        days = {}
        for x in r:
            d = int(x['first_t'] // 86400)
            days[d] = days.get(d, 0) + x['pnl_liquidated_usd']
        fills, vol = sum(x['fills'] for x in r), sum(x['volume_usd'] for x in r)
        t = newey_west_t(inc)
        checks = {
            f'{len(days)} days >= {a.min_days}': len(days) >= a.min_days,
            f'{fills} fills >= {a.min_fills}': fills >= a.min_fills,
            f't {t:.2f} > {need:.2f}': t > need,
            'survives double latency': sum(x['pnl_liquidated_usd'] for x in slow) > 0,
            '60% of days profitable': np.mean([v > 0 for v in days.values()]) >= .6,
            'within request budget': all(x['requests_left'] >= 1 for x in r),
            'no halts': not any(x['halted'] for x in r),
        }
        rows.append(dict(alpha=alpha, pnl=sum(x['pnl_liquidated_usd'] for x in r), t=t, fills=fills, volume=vol,
                         mark=sum(x['markout_30s_bp'] * x['volume_usd'] for x in r) / vol if vol else 0,
                         dd=max(x['max_drawdown_usd'] for x in r), checks=checks, ok=all(checks.values()),
                         last=max(x['first_t'] + x['seconds'] for x in r)))
    rows.sort(key=lambda x: (-x['ok'], -x['t']))
    print(f'{len(a.data)} sessions, {len(tried)} alpha/config pairs tried so far, t must exceed {need:.2f}\n')
    print(f'{"alpha":32s} {"net $":>9s} {"net bp":>7s} {"t":>6s} {"fills":>7s} {"mark30":>7s} {"maxDD $":>8s}  verdict')
    for x in rows:
        print(f'{x["alpha"][-32:]:32s} {x["pnl"]:9.2f} {1e4 * x["pnl"] / x["volume"] if x["volume"] else 0:7.2f} {x["t"]:6.2f} '
              f'{x["fills"]:7d} {x["mark"]:7.2f} {x["dd"]:8.2f}  {"PASS" if x["ok"] else "FAIL"}')
        for name, ok in x['checks'].items():
            if not ok:
                print(f'{"":32s}   failed: {name}')
    out = pathlib.Path(a.passport)
    best = rows[0]
    if best['ok']:
        out.write_text(json.dumps(dict(verdict='PASS', alpha=best['alpha'], alpha_sha256=sha(best['alpha']), config=config,
                                       t=best['t'], net_usd=best['pnl'], last_data=int(best['last'])), indent=1))
        print(f'\nwrote {out}')
    else:
        print('\nno alpha earned a passport')


if __name__ == '__main__':
    main()
