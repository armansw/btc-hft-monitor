# mm: bring an alpha, run a market maker

Automated market making on every liquid Hyperliquid perpetual. You supply a short-horizon price
prediction. The platform does quoting, queueing, inventory, risk, order recovery and accounting.
The same engine code runs in backtest, paper and live.

```
captures ──> research.py ──> weights.json ─┐
             your own .so / .json ─────────┼─> arena.py ──> passport.json ──> mm live --mainnet
live data ─> mm record ──> *.mmr ──────────┘    (evidence gate)
```

**It ships without a proven edge.** With `--alpha none` it is a plain inventory-skewed quoter. Expect
that to lose money: see [Economics](#economics). Finding the alpha is your job; the tools here
are built to tell you honestly whether you have one.

## Build

Ubuntu 24.04, GCC 13+:

```bash
sudo apt install g++ make libboost-dev nlohmann-json3-dev libsecp256k1-dev libsimdjson-dev libssl-dev
```
```bash
pip install -r mm/tests/requirements.txt
```
```bash
make -C mm mm check
```

## Workflow

Run everything from the repository root.

1. **Record.** Several days, one file per day, about 3 GB per day for 71 symbols.
   ```bash
   mm/mm record day1.mmr --config mm/config.json --seconds 86400
   ```
2. **Fit** on early days (or write your own alpha, below).
   ```bash
   python3 mm/research.py mm/alphas/mine.json day1.mmr day2.mmr
   ```
3. **Judge** on days the model has never seen.
   ```bash
   python3 mm/arena.py --config mm/config.json --alphas none mm/alphas/mine.json --data day3.mmr day4.mmr day5.mmr day6.mmr day7.mmr
   ```
4. **Paper trade** on live data. Status is printed and kept in `run/status.json`.
   ```bash
   mm/mm paper --config mm/config.json --alpha mm/alphas/mine.json
   ```
5. **Testnet**, then mainnet. Use a dedicated account with only the money you accept losing, and an
   agent (API) key, which can trade but not withdraw. Keys come from the environment only.
   ```bash
   HL_ADDRESS=0x... HL_AGENT_KEY=0x... mm/mm live --config mm/testnet.json --alpha mm/alphas/mine.json
   ```
   ```bash
   HL_ADDRESS=0x... HL_AGENT_KEY=0x... mm/mm live --mainnet --passport passport.json --config mm/config.json --alpha mm/alphas/mine.json
   ```
   Run the watchdog next to it, as a separate process with the same environment:
   ```bash
   HL_ADDRESS=0x... HL_AGENT_KEY=0x... mm/mm guard --mainnet
   ```

## Writing an alpha

Two forms, same interface:

* **Weights file.** JSON with `coef` per feature name, optional `per_symbol` overrides and `clip_bp`.
* **Shared library.** Four C functions, see `alpha.h` and `alphas/example.c`. It can also widen quotes
  or switch off a side. Any language that exports C functions works.

Features cover book imbalance, order flow, trade flow, momentum, BTC as market factor, gap to
Binance, funding, oracle premium, spread and volatility. All are defined in `alpha.h`.

A plugin is native code running inside the trading process, with access to its keys. Only load ones you trust.

## The evidence gate

`arena.py` issues a passport only when the alpha, after fees and liquidation costs, is profitable on
at least 5 separate days and 500 fills, is significant after correcting for *every variant ever
tried*, survives doubled latency, wins on 60% of days and stays inside the request budget. The
passport is tied to the exact alpha file and config and expires 14 days after its last data point.
`--no-passport` bypasses it. That is your money and your call.

## Risk controls

| Control | Behaviour |
|---|---|
| `max_pos_usd`, `max_gross_usd`, `max_net_usd` | Checked against the worst case where every open order fills |
| `max_loss_usd` | Session loss, and loss of account value since 00:00 UTC, which survives restarts |
| Halt | Cancel, flatten with reduce-only orders, write `run/HALTED`, refuse to start until you delete it |
| `touch run/STOP` | Halts immediately |
| Stale data, volatility spike, lost session | Quotes are pulled; every order of unknown state is looked up |
| Per-symbol bench | A symbol whose fills reliably lose money is dropped for an hour |
| Reconciliation | The exchange's positions win after three consecutive disagreements |
| `mm guard` | Cancels all orders if the trading process stops responding for 10 s. It does not close positions |
| `mm flatten` | Closes everything by hand |

Set `MM_ALERT_CMD` to a program that takes one message argument to be told about halts. Deposits and
withdrawals during the day distort the daily loss figure. Exit codes: 0 clean, 3 halted, 4 stopped with open positions.

## Economics

What decides whether this makes money, in order:

1. **Fees against spread.** Base maker fee is 1.5 bp per side. On BTC, ETH, SOL, HYPE and XRP half the
   spread is 0.1 to 0.4 bp. Quoting there without a real prediction or a maker rebate loses by
   construction, so `min_spread_bp` skips such symbols by default.
2. **Request budget.** A new address may send about 10,000 requests plus one per dollar traded. Requoting
   freely across 70 symbols burns that in hours. The engine rations requests over `pace_h` hours. Check your
   allowance: the engine reads it from the venue in live mode.
3. **Latency.** Set `rtt_ms` to what you measure from your own server: feed delay plus order round trip.
   This matters more than anything done inside this process. Microseconds in the engine do not.
4. **Volume.** Outside the top few coins, daily volume is small. Edge times achievable share caps income.

### First real measurement

One hour, 22 December 2026, 07:57 to 08:57 UTC, 71 symbols, shipped config, 600 ms round trip:

| Alpha | Fills | Volume | Net PnL | Edge at fill | Markout 1 s | Markout 30 s |
|---|---|---|---|---|---|---|
| none | 184 | $2,724 | -$0.74 | +1.9 bp | -4.1 bp | -6.0 bp |
| example.so | 149 | $2,210 | +$2.07 | +1.9 bp | -3.4 bp | -6.1 bp |

Markouts are before fees. The PnL is noise: the markouts say every fill was, on average, on the wrong side
within a second. Both fail the gate. Linear models fitted on 70% of this hour showed no usable signal on the
other 30%. Binance data was unavailable from the test machine, so the reference gap remains untested.
An alpha has to recover roughly the markout plus the fee, or avoid the fills that cause it.

## What the simulator does and does not know

It is pessimistic about queues: join at the back, no credit for cancellations ahead, instant full fill when
the price trades through. It does not know hidden liquidity, your own effect on others, or latency spikes.
Treat a backtest as a reason to paper trade, and paper as a reason to trade small.

## Limits

* One venue for execution. Binance is a price reference only, and is unavailable from some countries;
  the engine then runs without the reference features.
* Cross-margin perps only. No spot, no hedging on a second venue, no sub-accounts or vaults.
* The order path has been tested against a mock venue that verifies signatures with the official SDK and
  injects disconnects and lost messages. The real testnet accepts its signatures (it recovers the right signer
  for orders and cancels), but no order has rested or filled on a real venue yet.
* The request allowance, minimum order size and fee defaults should be checked against the current venue documentation.
