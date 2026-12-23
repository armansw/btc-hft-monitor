"""The real `mm live` binary against the mock venue, over TLS, with and without faults."""
import json, os, pathlib, signal, socket, ssl, subprocess, sys, time, urllib.request
import pytest
Account = pytest.importorskip('eth_account').Account
pytest.importorskip('aiohttp')
HERE = pathlib.Path(__file__).parent
MM = HERE.parent / 'mm'


class Rig:
    def __init__(self, tmp, faults, venue='hyperliquid'):
        self.tmp, self.name = tmp, venue
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', tmp / 'k', '-out', tmp / 'c', '-days', '2',
                        '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost'], check=True, capture_output=True)
        with socket.socket() as s:
            s.bind(('127.0.0.1', 0))
            self.port = s.getsockname()[1]
        user, agent = Account.create(), Account.create()
        self.env = dict(os.environ, SSL_CERT_FILE=str(tmp / 'c'), HL_ADDRESS=user.address, HL_AGENT_KEY=agent.key.hex(),
                        BINANCE_API_KEY='test-key', BINANCE_API_SECRET='test-secret')
        mock, who = ('mock_binance.py', ('test-key', 'test-secret')) if venue == 'binance' else ('mock_venue.py', (user.address, agent.address))
        self.venue = subprocess.Popen([sys.executable, HERE / mock, str(self.port), tmp / 'c', tmp / 'k', *who, '1' if faults else '0'])
        for _ in range(100):
            try:
                self.debug()
                break
            except OSError:
                time.sleep(.1)

    def debug(self, path='debug'):
        ctx = ssl.create_default_context(cafile=self.tmp / 'c')
        op = urllib.request.build_opener(urllib.request.ProxyHandler({}), urllib.request.HTTPSHandler(context=ctx))
        return json.load(op.open(f'https://localhost:{self.port}/{path}', timeout=5))

    def args(self, cmd, *extra):
        return [MM, cmd, '--host', f'localhost:{self.port}', '--dir', self.tmp / 'run', '--set', 'venue=' + self.name, '--set', 'ref=none', '--set', 'warmup_s=2',
                '--set', 'vol_mult=0', '--set', 'max_sigma_bp=100', '--set', 'bench_fills=0', *extra]

    def popen(self, *a):
        return subprocess.Popen(self.args(*a), env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)


VENUES = pytest.mark.parametrize('venue', ['hyperliquid', 'binance'])


@pytest.fixture(params=[(v, f) for v in ('hyperliquid', 'binance') for f in (False, True)], ids=lambda p: p[0] + ('-faulty' if p[1] else '-clean'))
def rig(request, tmp_path):
    r = Rig(tmp_path, request.param[1], request.param[0])
    r.faults = request.param[1]
    yield r
    r.venue.kill()


def wait(p, t=40):
    out, err = p.communicate(timeout=t)
    return out, err


def test_session(rig):
    session(rig)


@pytest.mark.skipif((os.cpu_count() or 1) < 4, reason='needs 4 CPUs')
@VENUES
def test_low_latency_session(tmp_path, venue):
    # Same faults, same guarantees, but nothing ever sleeps.
    rig = Rig(tmp_path, True, venue)
    rig.faults = True
    try:
        r = session(rig, '--low-latency', '2,3')
        assert 0 < r['reaction_us']['median'] <= r['reaction_us']['p99']
    finally:
        rig.venue.kill()


@pytest.mark.parametrize('cpus', ['2', '2,2', '2,9999', '-1,2', '2,3x', 'a,b'])
def test_low_latency_refuses_bad_cpus(cpus, tmp_path):
    r = subprocess.run([MM, 'paper', '--dir', tmp_path / 'r', '--low-latency', cpus], capture_output=True, text=True, timeout=10)
    assert r.returncode == 1 and 'two different CPU numbers' in r.stderr


def session(rig, *extra):
    out, err = wait(rig.popen('live', '--seconds', '24', '--set', 'pace_h=0.1', '--set', 'tol_bp=0.2', *extra), 60)
    r, v = json.loads(out), rig.debug()
    print(v, '\n', err)
    assert v['bad'] == [] and v['open'] == 0
    assert v['orders'] > 60 and v['fills'] > 10 and not r['halted']
    held = {s['symbol']: s['position'] for s in r['symbols']}
    for c, p in v['pos'].items():  # our books equal the exchange's, even with lost messages
        assert held.get(c, 0) == pytest.approx(p, abs=1e-6), c
    # Binance recovery reports the cumulative fill, so two partial fills missed during an outage arrive as one.
    assert r['fills'] == v['fills'] or (rig.faults and rig.name == 'binance' and r['fills'] < v['fills'])
    assert 'mismatch' not in err
    assert v['max_open'] <= 8  # never more than one order per side and symbol
    if rig.faults:
        assert v['drops'] >= 2
    f = subprocess.run(rig.args('flatten'), env=rig.env, capture_output=True, text=True, timeout=30)
    assert f.returncode == 0, f.stderr
    return r
    assert not any(rig.debug()['pos'].values())


@VENUES
def test_stop_file_flattens_and_latches(tmp_path, venue):
    rig = Rig(tmp_path, False, venue)
    try:
        p = rig.popen('live')
        for _ in range(200):
            time.sleep(.1)
            if any(rig.debug()['pos'].values()): break
        (tmp_path / 'run' / 'STOP').touch()
        out, err = wait(p)
        v = rig.debug()
        assert p.returncode == 3 and json.loads(out)['halt_reason'] == 'STOP file', err
        assert v['open'] == 0 and not any(v['pos'].values()) and v['bad'] == []
        (tmp_path / 'run' / 'STOP').unlink()
        out, err = wait(rig.popen('live', '--seconds', '1'))
        assert 'previous session halted' in err  # stays down until a human looks
    finally:
        rig.venue.kill()


@VENUES
def test_guard_cancels_after_crash(tmp_path, venue):
    rig = Rig(tmp_path, False, venue)
    p = rig.popen('live', '--set', 'min_edge_bp=300')  # far quotes: nothing but the guard can remove them
    g = rig.popen('guard')
    try:
        for _ in range(200):
            time.sleep(.1)
            if rig.debug()['open'] >= 4: break
        p.kill()
        time.sleep(1)
        assert rig.debug()['open'] > 0  # orphaned quotes
        for _ in range(200):
            time.sleep(.1)
            if rig.debug()['open'] == 0: break
        assert rig.debug()['open'] == 0
        g.send_signal(signal.SIGTERM)
        assert 'guard cancelled' in wait(g)[1]
    finally:
        p.kill(); g.kill(); rig.venue.kill()


def test_mainnet_needs_passport(tmp_path):
    r = subprocess.run([MM, 'live', '--mainnet', '--dir', tmp_path / 'r', '--passport', tmp_path / 'none'], capture_output=True, text=True)
    assert r.returncode == 1 and 'none' in r.stderr


def test_untrusted_certificate_is_refused(tmp_path):
    rig = Rig(tmp_path, False)
    try:
        env = dict(rig.env)
        env.pop('SSL_CERT_FILE')
        r = subprocess.run(rig.args('live', '--seconds', '1'), env=env, capture_output=True, text=True, timeout=30)
        assert r.returncode == 1 and 'certificate verify failed' in r.stderr
    finally:
        rig.venue.kill()


def test_second_client_on_the_account_halts_us(tmp_path):
    """Split brain: two instances on one account must never keep trading against each other."""
    rig = Rig(tmp_path, False, 'binance')
    try:
        p = rig.popen('live', '--seconds', '30')
        for _ in range(200):
            time.sleep(.1)
            if rig.debug()['orders'] >= 4: break
        rig.debug('foreign')
        out, err = wait(p)
        assert p.returncode == 3 and 'another client' in json.loads(out)['halt_reason'], err
        assert rig.debug()['open'] == 0
    finally:
        rig.venue.kill()
