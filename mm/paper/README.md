# Paper tests

Two frozen rules, each judged only on days after it was written down.

## Against the crowd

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

## New listings, 100 bp wide

The rule is at the top of [listing_paper.py](../listing_paper.py) and was frozen on 2026-12-25. Only coins listed from 2026-12-26 on count.
Needs `pyarrow` as well, and the built `mm` (`make -C mm mm`):

```bash
python3 mm/listing_paper.py
```

* `listings.csv`: one line per coin and day. Append-only. Fills, volume and net result at zero maker fee, and at base fees.
* **New tickers must be labelled here first**, in `labels.csv`: `NAMEUSDT,coin,<today>` or `NAMEUSDT,other,<today>` for stocks, indexes, metals and stablecoins.
  Until then the ticker is listed by name and not simulated, so that nobody labels by profit. Most new tickers are stocks.
* Before each use the simulator must reproduce a known day exactly. If it does not, nothing is recorded.

**Verdict, fixed in advance.** Decided once, after 365 days and 40 coins, whichever is later. Passes if the net result at zero maker fee is
positive, t by coin and t by month are both above 2, and it stays positive without the best three coins. Fails otherwise, or at a $500 drawdown.

**It is slow, and a fail proves little.** Binance listed 45 coins from January to November 2026, but only 7 of them from July on. At that pace 40 coins
take more than two years. Resampling the past: without an edge, 0 to 4% of such tests pass. With one as strong as in 2026, 73% pass, with the
average one since April 2024 only 14%, because a few coins make most of the profit.

**Not modelled:** queue position (only trades through our price fill us), price impact, funding, rejected orders, exchange limits.
