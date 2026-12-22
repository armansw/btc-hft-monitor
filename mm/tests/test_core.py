"""Offline checks: C++ units, determinism, and whether the evidence gate can be fooled."""
import json, pathlib, subprocess, sys
import pytest
HERE = pathlib.Path(__file__).parent
ROOT = HERE.parent
MM = ROOT / 'mm'


def mm(*a, **k):
    return subprocess.run([MM, *map(str, a)], capture_output=True, text=True, **k)


def synth(path, seed, **k):
    r = mm('synth', path, '--seed', seed, *[x for q in k.items() for x in ('--' + q[0], q[1])])
    assert r.returncode == 0, r.stderr
    return path


def test_units():
    r = subprocess.run([HERE / 'unit', HERE / 'vectors.json'], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr


def test_backtest_is_deterministic_and_books_balance(tmp_path):
    d = synth(tmp_path / 'a', 1, seconds=3600, impact=1)
    a = mm('backtest', d, '--journal', tmp_path / 'j')
    assert a.stdout == mm('backtest', d).stdout and a.returncode == 0
    r = json.loads(a.stdout)
    # Independent recomputation from the journal alone.
    pos, cash, orders = {}, 0.0, {}
    for line in open(tmp_path / 'j'):
        t, op, sym, oid, side, px, sz, x = line.split(',')
        side, px, sz = int(side), float(px), float(sz)
        if op in ('NEW', 'FLATTEN'):
            orders[oid] = sz
        elif op == 'FILL':
            orders[oid] -= sz
            assert orders[oid] > -1e-9  # never filled beyond the order
            pos[sym] = pos.get(sym, 0) + side * sz
            cash -= side * sz * px + float(x)
    assert r['fills'] > 100
    for s in r['symbols']:
        assert pos.get(s['symbol'], 0) == pytest.approx(s['position'], abs=1e-7)
    # Remaining value = cash + positions; mids are bounded by the reported equity.
    assert abs(r['pnl_mid_usd'] - cash - r_value(d, pos)) < .02 + abs(r['funding_paid_usd'])


def r_value(path, pos):
    """Mark positions with the last mid seen in the feature export."""
    import numpy as np
    out = pathlib.Path(str(path) + '.f')
    assert mm('features', path, out).returncode == 0
    a = np.fromfile(out).reshape(-1, 18)
    names = [s['name'] for s in json.loads(open(path, 'rb').read()[11:].split(b']', 1)[0] + b']')]
    return sum(p * a[a[:, 1] == names.index(s)][-1, 2] for s, p in pos.items())


def test_truncated_capture_is_usable_and_corrupt_is_not(tmp_path):
    raw = open(synth(tmp_path / 'a', 1, seconds=300), 'rb').read()
    (tmp_path / 'cut').write_bytes(raw[:-13])
    assert mm('backtest', tmp_path / 'cut').returncode == 0
    (tmp_path / 'bad').write_bytes(raw[:5000] + b'\xff' * 200 + raw[5200:])
    assert mm('backtest', tmp_path / 'bad').returncode == 1


def arena(tmp, data, *alphas, days=5):
    r = subprocess.run([sys.executable, ROOT / 'arena.py', '--config', tmp / 'c.json', '--alphas', *alphas, '--data', *data,
                        '--ledger', tmp / 'l', '--passport', tmp / 'p', '--min-days', str(days)], capture_output=True, text=True, cwd=tmp)
    print(r.stdout, r.stderr)
    return r


@pytest.fixture
def cfg(tmp_path):
    (tmp_path / 'c.json').write_text(json.dumps(dict(ref='none')))
    return tmp_path


def test_gate_rejects_worthless_alphas(cfg):
    """Unpredictable market with adverse selection: nothing here deserves a passport."""
    data = [synth(cfg / f'd{i}', i, seconds=3600, impact=3) for i in range(1, 7)]
    alphas = ['none']
    for k in range(4):
        f = cfg / f'junk{k}.json'
        f.write_text(json.dumps(dict(coef={'imb1': k - 1.5, 'ofi': 1 - k * .5, 'ret1': .2 * k})))
        alphas.append(f)
    r = arena(cfg, data, *alphas)
    assert r.returncode == 0 and 'no alpha earned a passport' in r.stdout and not (cfg / 'p').exists()


def test_gate_accepts_a_real_edge_and_binds_the_passport(cfg):
    data = [synth(cfg / f'd{i}', i, seconds=3600) for i in range(1, 7)]
    r = arena(cfg, data, 'none')
    p = json.loads((cfg / 'p').read_text())
    assert p['verdict'] == 'PASS' and 'PASS' in r.stdout
    assert 'no alpha' in arena(cfg, data[:3], 'none').stdout  # same edge, too few days
    # Live refuses it for another config, and for stale evidence, before touching the network.
    base = ['live', '--mainnet', '--dir', cfg / 'run', '--passport', cfg / 'p', '--config', cfg / 'c.json']
    assert 'different config' in mm(*base, '--set', 'quote_usd=1000').stderr
    assert 'older than 14 days' in mm(*base).stderr


def test_research_finds_the_planted_signal(cfg):
    train = [synth(cfg / f't{i}', i, seconds=3600, lag=2) for i in (20, 21)]
    r = subprocess.run([sys.executable, ROOT / 'research.py', cfg / 'm.json', *train], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert float(r.stdout.split('held-out correlation ')[1].split(',')[0]) > .2, r.stdout
    assert json.loads((cfg / 'm.json').read_text())['coef']['refgap'] > .3
    # In a market with no signal it must report none.
    null = synth(cfg / 'n', 30, seconds=3600)
    r = subprocess.run([sys.executable, ROOT / 'research.py', cfg / 'z.json', null], capture_output=True, text=True)
    assert abs(float(r.stdout.split('held-out correlation ')[1].split(',')[0])) < .05, r.stdout
    leak = arena(cfg, train, cfg / 'm.json')
    assert leak.returncode and 'trained on' in leak.stderr
    # The fitted alpha must improve fills against no alpha on unseen data.
    d = synth(cfg / 'o', 40, seconds=7200, lag=2, impact=3)
    m = {a: json.loads(mm('backtest', d, '--alpha', a).stdout) for a in ('none', cfg / 'm.json')}
    assert m[cfg / 'm.json']['markout_30s_bp'] > m['none']['markout_30s_bp']


def test_import_price_grid():
    np = pytest.importorskip('numpy')
    pytest.importorskip('pyarrow')
    sys.path.insert(0, str(ROOT))
    from import_binance import grid
    assert grid(np.array([.001523, .00153])) == pytest.approx(1e-6)  # used to come out as 1000
    assert grid(np.array([67000.1, 67000.0])) == pytest.approx(.1) and grid(np.array([3000., 12000.])) == 1000


def test_import_drops_empty_book(tmp_path):
    pytest.importorskip('pyarrow')
    import subprocess, zipfile
    files = {'bookTicker': 'update_id,best_bid_price,best_bid_qty,best_ask_price,best_ask_qty,transaction_time,event_time\n'
                           '1,0,0,0,0,1000,1001\n2,1.01,5,0,0,1002,1003\n3,1.01,5,1.03,5,1004,1005\n',
             'aggTrades': 'agg_trade_id,price,quantity,first_trade_id,last_trade_id,transact_time,is_buyer_maker\n1,1.03,2,1,1,1006,false\n'}
    for k, v in files.items():
        with zipfile.ZipFile(tmp_path / f'NEWUSDT-{k}-2024-01-01.zip', 'w') as z:
            z.writestr('x.csv', v)
    r = subprocess.run([sys.executable, ROOT / 'import_binance.py', tmp_path / 'o.mmr', '--day', '2024-01-01', '--symbols', 'NEW',
                        '--cache', tmp_path], capture_output=True, text=True)
    assert r.returncode == 0 and 'NEWUSDT: 1 quotes, 1 trades' in r.stdout and 'tick 0.01' in r.stdout, r.stdout + r.stderr
