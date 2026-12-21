# BTC passive execution lab v4

The C++20 maker is a simulator. It has no exchange transport. The testnet probe is separate. No key is required for data or research.

    make check
    python3 report.py depth.txt
    node depth.mjs new.txt 100
    python3 report.py new.txt

Use Node 22, Python 3 with NumPy and GCC 15. Only use captures from a successful exit. File creation is exclusive. The collector stops on feed errors or 15 seconds without either spot or target book updates. No separate trade heartbeat. Quotes and trades are ordered by local receipt. B denotes Binance BTCUSDT, L denotes a Hyperliquid BTC snapshot or touch and T denotes an aggressor print. Older books and prints at or before the newest book timestamp are discarded. That can miss executions. The data cannot reconstruct exchange priority. No continuous full depth or guaranteed gap detection.

The fair price adjusts the midpoint using inverse-rank weighted size imbalance, smoothed spot basis and a 1 bp inventory skew per lot. This heuristic is uncalibrated. Passive orders join behind visible quantity, with no cancellation credit. Through prints clear the simulated queue. Partial fills can aggregate into one hedge. Orders and cancellations take 10 ms. The next Binance update after a 10 ms delay prices a simulated hedge. Spot shorting assumes existing inventory or borrowing. USD and USDT are treated at parity. No impact, funding, borrow costs, margin model or order acknowledgments. Spot hedge and exit each assume 10 bp, perpetual entry 1.5 bp and exit 4.5 bp, plus a 1 bp entry hurdle buffer. Equity includes estimated liquidation costs. Markouts use the first mid 250–500 ms after a fill and exclude fees.

./maker reads stdin. --stress bypasses the edge requirement only. Never treat stress fills as strategy performance. A STOP file in the working directory latches the paper halt at the next event. The simulator continues accounting for pending cancellations and hedges. Exit 3 means halt or pending hedge. Replay from the beginning after a crash. No real positions are closed.

## Isolated testnet probe

Install requirements-testnet.txt in a dedicated environment. Run python3 test_sdk.py offline. The mock recovery test is part of make check. No remote order was tested.

sandbox_order.py supports recover and probe. Only use a dedicated, empty Hyperliquid testnet account and a dedicated testnet agent. Provide HL_TESTNET_ADDRESS and HL_TESTNET_AGENT_KEY through a local secret manager. Never supply production keys. Keep the same private working directory and preserve testnet.sqlite and testnet.lock. The probe schedules account-wide cancellation, attempts one 0.001 BTC post-only buy 1% below bid, queries its client ID and requests cancellation. A fill is possible. STOP blocks new submissions but does not cancel existing orders. The exchange timer cancels orders only. A crash may leave that timer armed. Run recover before considering another probe. Unresolved status or a fill requires independent account inspection. Never clear the database to bypass a lock. Account-wide scheduled cancellation may be unavailable for a given account. The probe aborts on refusal.

## Release decision

No funded launch. Require continuous depth and trade completeness checks, measured queue and network latency, a validated net edge across independent days, venue-specific precision and balances, integrated order and hedge reconciliation, independent risk supervision, tested failover and account-level sandbox drills. See README.md and STUDY.md for the earlier research modules.
