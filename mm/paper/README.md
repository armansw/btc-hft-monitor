# Paper test: against the crowd

No orders, no keys, no real money. The rule is described at the top of [crowd_paper.py](../crowd_paper.py) and was frozen on 2026-12-22,
before the first day counted (2026-12-23). Background and history: [FINDINGS.md](../FINDINGS.md).

Needs Python 3.11+ and `numpy`:

```bash
python3 mm/crowd_paper.py
```

It catches up on missed days by itself. Best run daily between 11:00 and 01:00 UTC and committed, so that git proves the positions were
written down before the day-late trade. The first run downloads about two months of data and takes several minutes.

* `weights.csv`: positions per day. Append-only, never recomputed.
* `results.csv`: daily net returns. `pending` means Binance has not yet published that month's funding, and the number will change.
* `labels.csv`: which tickers are coins. New tickers are ignored until they get a line here.

**Verdict, fixed in advance.** Passes with t of 2 or more for "on time" after at least 365 days. Fails at a 40% drawdown.
At the strength seen in 2022 and 2026 (Sharpe about 1.3) a pass takes **more than two years**. At the 2.2 of the years it was chosen on, about one.
A good first month means nothing.

**Not modelled:** price impact, missed fills, exchange limits, liquidation. "On time" also assumes the data was read live at 01:00 UTC, which needs
access to Binance's API. "One day late" does not.
