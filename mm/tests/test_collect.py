"""The multi-venue recorder against a misbehaving mock of all three exchanges."""
import collections, json, os, pathlib, signal, socket, ssl, struct, subprocess, sys, time, urllib.request
import pytest
pytest.importorskip('aiohttp')
pa = pytest.importorskip('pyarrow')
np = pytest.importorskip('numpy')
HERE = pathlib.Path(__file__).parent
MM = HERE.parent / 'mm'
BOOK, BBO, TRADE, REF, CTX, GAP = range(1, 7)
DROP = float(os.environ.get('DROP', 4))
E = collections.namedtuple('E', 'type side sym t x bid ask')


def load(path):  # independent of the C++ reader
    raw = pa.input_stream(str(path), compression='zstd').read()
    assert raw[:7] == b'MMREC1\n'
    n = struct.unpack('<I', raw[7:11])[0]
    names, p, out = [s['name'] for s in json.loads(raw[11:11 + n])], 11 + n, []
    while p < len(raw):
        k, side, nb, na, s, t, x = struct.unpack_from('<BbBBHqq', raw, p)
        v = struct.unpack_from('<%dd' % (2 * (nb + na)), raw, p + 22)
        l = list(zip(v[::2], v[1::2]))
        out.append(E(k, side, names[s], t, x, l[:nb], l[nb:]))
        p += 22 + 16 * (nb + na)
    return names, out


@pytest.fixture(scope='module')
def rig(tmp_path_factory):
    tmp = tmp_path_factory.mktemp('collect')
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', tmp / 'k', '-out', tmp / 'c', '-days', '2',
                    '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost'], check=True, capture_output=True)
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
    mock = subprocess.Popen([sys.executable, HERE / 'mock_markets.py', str(port), tmp / 'c', tmp / 'k'])
    op = urllib.request.build_opener(urllib.request.ProxyHandler({}), urllib.request.HTTPSHandler(context=ssl.create_default_context(cafile=tmp / 'c')))
    debug = lambda p='debug': json.load(op.open(f'https://localhost:{port}/{p}', timeout=5))
    for _ in range(100):
        try: debug(); break
        except OSError: time.sleep(.1)
    cmd = lambda d, *a: subprocess.Popen([MM, 'collect', d, '--host', f'localhost:{port}', *a], env=dict(os.environ, SSL_CERT_FILE=str(tmp / 'c')), stderr=subprocess.PIPE, text=True)
    yield cmd, debug, tmp
    mock.kill()


@pytest.fixture(scope='module')
def run(rig):
    cmd, debug, tmp = rig
    time.sleep((1 - time.time()) % 10)  # one second into a ten-second file
    p = cmd(tmp / 'd', '--rotate', '10', '--seconds', '17')
    time.sleep(DROP)                    # connections break in the middle of it, not while files change hands
    debug('drop')
    err = p.communicate(timeout=60)[1]
    assert p.returncode == 0, err
    files = collections.defaultdict(list)
    for f in sorted((tmp / 'd').glob('*.zst')): files[f.name.split('-')[0]].append((f, *load(f)))
    assert not list((tmp / 'd').glob('*.part'))
    return files, err, debug()


def test_the_right_coins_are_recorded(run):
    files, err, _ = run
    names = {v: set(f[0][1]) for v, f in files.items()}
    assert names == {'hyperliquid': {'BTC', 'kSHIB', 'TWIN', 'GONE'}, 'binance': {'BTCUSDT', '1000SHIBUSDT', 'TWINUSDT', 'GONEUSDT'},
                     'bybit': {'BTCUSDT', 'SHIB1000USDT', 'GONEUSDT'}}
    assert 'TWINUSDT is priced unlike' in err and 'Bybit refused' in err


def test_rotation_leaves_no_hole(run):
    for v, f in run[0].items():
        assert len(f) >= 2, v
        for (_, _, a), (_, _, b) in zip(f, f[1:]):
            assert b[0].t < a[-1].t, v  # the new file was already recording when the old one ended


def test_bybit_book_is_exact_despite_lost_messages(run):
    files, _, d = run
    assert d['skipped'] and d['resnapshots'] and d['dropped']
    n = lost = seen = wanted = 0
    for _, _, ev in files['bybit']:
        for name in ('BTCUSDT', 'SHIB1000USDT'):
            truth = collections.defaultdict(list)
            for t, b, a in d['truth'][name]: truth[t].append((b, a))
            for e in ev:
                if e.sym != name: continue
                if e.type == BOOK:
                    n += 1
                    assert any(np.allclose(e.bid, b) and np.allclose(e.ask, a) for b, a in truth[e.x // 1000]), e
                lost += e.type == GAP and e.side < 0
            # Complete, too: every change among the best five levels is there, except while waiting for a new snapshot.
            mine = [e for e in ev if e.sym == name]
            got, down, holes = {e.x // 1000 for e in mine if e.type == BOOK}, None, []
            for e in mine:
                if e.type == GAP and e.side < 0: down = down or e.t
                elif e.type == BOOK and down: holes.append((down // 1000 - 100, e.t // 1000 + 100)); down = None
            first = min(got) + 200
            for (_, b0, a0), (t, b, a) in zip(d['truth'][name], d['truth'][name][1:]):
                if (b, a) != (b0, a0) and first < t < max(got) and not any(x <= t <= y for x, y in holes): wanted += 1; seen += t in got
    assert n > 100 and lost >= 2 and wanted > 100 and seen == wanted


def test_gaps_trades_and_context(run):
    for v, fs in run[0].items():
        ev = [e for f in fs for e in f[2]]
        assert all(a.t <= b.t for f in fs for a, b in zip(f[2], f[2][1:]))
        down = [e for e in ev if e.type == GAP and e.side < 0]
        assert down and any(e.type == GAP and e.side > 0 for e in ev), v
        t = [e for e in ev if e.type == TRADE]
        assert t and {e.side for e in t} == {1 if v == 'hyperliquid' else -1}
    by = [e for f in run[0]['bybit'] for e in f[2]]
    assert len({(e.sym, e.t) for e in by if e.type == TRADE}) == sum(e.type == TRADE for e in by) - overlap(by)  # block trades are dropped
    c = [e for e in by if e.type == CTX]
    assert {e.bid[0] for e in c} == {(1.5, 1.6), (1.5, 1.7)} and {e.ask[0][0] for e in c} == {.0001}


def overlap(ev):
    k = collections.Counter((e.sym, e.t) for e in ev if e.type == TRADE)
    return sum(v - 1 for v in k.values())


def test_inspect_and_join(run, tmp_path):
    files, _, _ = run
    r = subprocess.run([MM, 'inspect', *[f[0] for v in files.values() for f in v]], capture_output=True, text=True)
    assert r.returncode == 1 and 'GONEUSDT' in r.stdout and 'clock' not in r.stdout
    big = {v: max(f, key=lambda x: len(x[2]))[0] for v, f in files.items()}
    subprocess.run([MM, 'join', big['hyperliquid'], big['bybit'], tmp_path / 'j.mmr.zst'], check=True, capture_output=True)
    names, ev = load(tmp_path / 'j.mmr.zst')
    ref = [e for e in ev if e.type == REF]
    assert {e.sym for e in ref} == {'BTC', 'kSHIB'} and all(a.t <= b.t for a, b in zip(ev, ev[1:]))
    own = {e.sym: e.bid[0][0] for e in ev if e.type == BBO}
    for e in ref: assert e.bid[0][0] == pytest.approx(own[e.sym], rel=.02)
    r = subprocess.run([MM, 'backtest', tmp_path / 'j.mmr.zst', '--set', 'ref=none'], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr


def test_killed_recorder_keeps_its_data_and_full_disk_stops_it(rig):
    cmd, _, tmp = rig
    p = cmd(tmp / 'k1', '--coins', 'BTC')
    time.sleep(12.5)
    p.kill(); p.wait()
    assert list((tmp / 'k1').glob('*.part'))
    p = cmd(tmp / 'k1', '--coins', 'BTC', '--seconds', '3')
    time.sleep(1)
    other = cmd(tmp / 'k1')
    assert 'another recorder' in other.communicate(timeout=10)[1] and other.returncode == 1
    p.communicate(timeout=20)
    assert not list((tmp / 'k1').glob('*.part'))
    old = sorted((tmp / 'k1').glob('bybit-*'))[0]
    assert subprocess.run([MM, 'inspect', old], capture_output=True, text=True).stdout.count('OK') == 1
    q = cmd(tmp / 'k2', '--min-free-gb', '1e9')
    assert 'GB free' in q.communicate(timeout=20)[1] and q.returncode == 5
    q = cmd(tmp / 'k3', '--coins', 'BTC')
    time.sleep(3)
    q.send_signal(signal.SIGTERM)
    q.communicate(timeout=10)
    assert q.returncode == 0 and len(list((tmp / 'k3').glob('*.zst'))) == 3
