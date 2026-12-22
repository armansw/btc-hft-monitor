# Crypto market maker

Record markets, research an idea, backtest it, paper trade and run a market maker on Binance and Hyperliquid perpetuals. You bring the alpha:
**it ships without a profitable strategy**, and [what we tried](mm/FINDINGS.md) is written down with numbers.

* **Start here:** [`mm/README.md`](mm/README.md)
* **Record your own data:** [rent a server, step by step](mm/deploy/SERVER.md)
* **License:** free for noncommercial use, [details below](#license)

The rest of this page describes the older BTC monitor in the top folder, where the project began. The platform in `mm/` does not use it.

# The older BTC market monitor and paper lab

Linux C++20, Make, Python 3 with NumPy. Native monitor also requires Boost.Beast, OpenSSL development headers, CA certificates and nlohmann JSON. Tested with GCC 15, Boost 1.90 and nlohmann 3.11.3. No account keys, order API or automated trading.

    make check
    make monitor
    ./monitor session.txt
    ./evaluate < session.txt
    ./core --paper < session.txt

Use a new capture filename each run. Stop with Ctrl-C. The final buffered records can be lost. Validate captures with ./core before evaluation. Plain ./core reads stdin in observation mode. make legacy uses the original Node 22 public feed bridge. Its reconnect behavior differs from the native monitor.

## Data path
One synchronous TLS WebSocket thread per venue. Full best bid and offer updates only. Binance BTCUSDT spot (0), Kraken BTC/USD spot (1), Hyperliquid BTC perpetual (2). A mutex orders delivery into a single state machine. Capture rows contain monotonic admission time in microseconds, venue, bid, ask and both sizes. Admission follows decoding. Local time cannot detect upstream delay. Logging and JSON allocations can stall ingestion. The SPSC queue belongs to offline replay.

A connection failure, malformed price, non-increasing Binance update ID, regressing Hyperliquid timestamp, 50 ms processing backlog or 15 s quote silence stops the native process. Inspect stderr and start a fresh session after checking venue health. No seamless recovery. No depth sequence recovery. Watch disk capacity. Captures grow without rotation.

## Model
Each microprice weights the two prices by opposite displayed quantity. Adjust both spot estimates by a 30 s exponential average of perpetual minus spot midpoint. Blend Binance, Kraken and Hyperliquid at 40/40/20. This assumes slow basis drift, including USDT/USD. Reject spreads over 20 bp, quotes older than 500 ms and adjusted reference divergence over 5 bp. Five seconds of elapsed warm-up after initialization or long gaps.

Evaluate samples eligible estimates at least 250 ms apart against the first target quote 250–350 ms later. Missing outcomes are excluded, which can bias results. Compare mean absolute errors in basis points with the contemporaneous target midpoint. Latency quantiles measure Engine::update including clock overhead and early exits, excluding network, parsing, locking, logging and execution.

## Paper assumptions
One 0.001 BTC lot, 3 lots maximum, $500 prospective exposure check at submission. Inventory skews reservation 1 bp per lot. Require 12 bp beyond touch. First target update 5–25 ms later can fill at touch within the limit with enough visible quantity. A missing update or invalidated signal can suppress fills. 100 ms cooldown. Assumed 5 bp fee each side. Equity marks to the closing touch including estimated exit fee. A $10 session loss latches a halt without flattening. Restart clears all state. No funding, partial fills or queue model.

## Capital deployment remains blocked
Require independent holdout performance after measured costs, realistic execution timing and stress tests. Implement authenticated order lifecycle, fixed-point venue rules, durable idempotency, reconciliation on restart, account-level limits, independent cancel/kill controls and operator alerts. Test disconnects, venue errors and failover in a sandbox before any funded rollout. Never use replay equity as an account balance.

## License
Source-available, not open source. [PolyForm Noncommercial 1.0.0](LICENSE.md): you may read, run, change and share this for study, research, testing and hobby use, and must pass on the license and the [NOTICE](NOTICE).

Any commercial use needs written permission from the owner first. The owner considers this to include trading real money for profit, running a fund or managed accounts, and selling software, signals or services built on it. To ask, open an issue at https://github.com/armansw/crypto-market-maker.
