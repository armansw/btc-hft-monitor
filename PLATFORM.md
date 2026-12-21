# BTC platform status

Build the research modules with make check. Run python3 ledger.py depth.txt audit.sqlite for both replay modes. The SQLite archive compares repeated successful runs by input hash and stress flag. Use a new archive when intentionally changing behavior. The audit independently reconstructs order transitions, partial fills, fees, cash, remaining orders, position limits and close-out equity using decimal arithmetic. It trusts the simulator for execution prices. It does not persist an interrupted process or query an exchange. See MAKER.md for assumptions.

## Release gates

| Area | Current evidence | Required before deploying capital |
|---|---|---|
| Data | BTC public feeds, sparse depth, separate recording tools | Gap detection, resynchronization, clock discipline and sustained full-depth capture |
| Pricing | Small offline comparisons and heuristic quoting | Independent results across regimes after measured costs |
| Execution | Paper maker and hedge, standalone testnet probe | Integrated venue adapters, order and fill reconciliation, partial rejects and restart drills |
| Risk | Session limits and offline audit | Separate risk process with account limits, collateral, open-order exposure and tested exchange cancellation |
| Operations | Local tests and replay | Backups, metrics, alert routing, independent failover and measured recovery time |
| Infrastructure | Local runs | Venue access, measured network paths, host tuning and load tests at deployment locations |
| Business | No entity or account services included | Operators, exchange agreements, custody, capital, controls and jurisdiction-specific review |

No claim is made about any other firm's internal architecture. For the included stress replay the final resting bid is unresolved. Do not use net position as the shutdown condition. Require confirmation of no open orders and individually reconciled balances and positions on each venue.
