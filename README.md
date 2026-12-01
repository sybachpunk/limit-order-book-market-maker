<!-- README.md is generated from docs/README.template.md by `make report`.
     Edit the template, not README.md. Every placeholder in double braces is
     filled from reports/summary.json; results are never typed by hand. -->

# An Exchange in a Box, and a Robot That Trades on It

A C++ matching engine that rebuilds a Nasdaq trading day message by message,
plus a market-making strategy that earns the bid-ask spread while managing risk.

The current results come from a synthetic trading day in LOBSTER format (SYNTH_2026-01-02_34200000_57600000_message_10.csv), generated because no LOBSTER sample is in `data/lobster/` yet; the strategy results below are therefore synthetic, not market results.

## What this is, in plain English
Every stock exchange keeps an order book: a list of everyone willing to buy below
the current price and sell above it, sorted by price and then by who arrived first.
When a buyer and a seller agree on a price, the exchange matches them.
This repo rebuilds that machine and checks it against the exchange's own record.

A market maker is like a currency exchange booth at an airport. It always offers to
buy a little cheaper and sell a little dearer, and earns the difference. The risk is
being stuck holding too much of something just before its price drops.

## Why this project is in my portfolio
- Systems: the C++ engine replays 7,657,143 exchange-style messages per
  second, with p99 add-order latency of 381 ns, on AMD Ryzen 5 PRO 4650U with Radeon Graphics, 12 logical CPUs at 2096 MHz, Windows
  (MSVC 19.44.35230.0, flags `/DWIN32 /D_WINDOWS /EHsc /O2 /Ob2 /DNDEBUG`).
- Correctness: the rebuilt book matches the order-book file at all top
  5 levels after 99.95% of 144,372 messages. A slow,
  independent Python book agrees with the C++ replay exactly: yes.
- Market knowledge: queue position, adverse selection, inventory risk.

## Results at a glance
| Strategy | Net PnL | Spread capture | Inventory PnL | Adverse selection (1 s / 10 s / 60 s) | Max inventory | Fills |
|---|---:|---:|---:|---:|---:|---:|
| Fixed spread | $1,609.00 | $4,648.00 | -$3,039.00 | $1,964.00 / $2,045.00 / $2,355.00 | 2,000 | 8,807 |
| Avellaneda-Stoikov | $2,789.00 | $3,882.50 | -$1,093.50 | $1,124.50 / $1,116.00 / $999.50 | 1,000 | 5,071 |

Both strategies quote 100 shares a side, requote once a second, and stop adding to a
side once inventory would pass 2,000 shares. Avellaneda-Stoikov uses the
measured session volatility (sigma = $0.64) and a risk aversion (gamma)
that skews its quotes by 4 ticks when inventory is at the limit.
Adverse selection is a cost: a positive number means the price moved against us
after we traded.

![PnL attribution](reports/pnl_attribution.png)
![Inventory paths](reports/inventory_paths.png)

### The gamma trade-off
Raising gamma (risk aversion) skews quotes harder against inventory. Across the sweep,
a skew of 0.25 ticks at the limit gives inventory swings of
160 shares (standard deviation) and $3,929.50 of spread
capture; a skew of 16 ticks gives 100 shares and
$3,471.50. Quotes must sit on the one-cent grid and are rounded away
from the mid, so even a tiny skew moves the quote on the side that would add to
inventory back by a whole tick, which can make the smallest gamma values behave alike.

![Gamma sweep](reports/gamma_sweep.png)

## How it works
1. Read the exchange's message log (new orders, cancels, trades).
2. Feed each message to the C++ engine and check the top 5 levels of the book
   after every step against the exchange's own snapshot.
3. Let the strategy post its own quotes, waiting in line like everyone else: a new
   quote joins the back of the queue, and only fills once the orders ahead of it
   have traded or cancelled, or a trade goes through its price.
4. Record fills, inventory and PnL, then explain where the money came from.

A data file starts mid-morning, so it mentions orders placed before it begins.
The replay seeds the book from the first snapshot and applies those unknown orders'
cancels and trades to the seeded liquidity. Mismatches that remain:
68 level comparisons: liquidity that rested before the file began, deeper than the seeded levels.

## Where the money comes from (and goes)
Spread capture is the booth's markup: what we earned versus trading at the mid price.
Inventory PnL is the gain or loss on stock held between trades. Net PnL is computed
separately from cash and the final position, and equals the two added together.
Adverse selection is the cost of trading with someone who knew more than you: the
price tends to move against you right after you fill.

## Efficiencies that are easy to miss
"Measured" values come from `reports/bench.md` (same hardware as above).

| Optimization | Why it is easy to miss | Measured | Where else it applies |
| --- | --- | --- | --- |
| Flat array of price levels indexed by tick, not `std::map` | `std::map` is the obvious sorted container | Replay throughput 1.3x (7,657,143 vs 5,885,835 msg/s); cancel 39 vs 60 ns mean | Time-bucketed schedulers, histogram counters, game grids |
| Intrusive linked list inside each Order | Separate `std::list` nodes feel cleaner | Not measured separately; cancel is an O(1) unlink | LRU caches, kernel-style task queues |
| Object pool for orders | Allocator cost is invisible in small tests | Zero heap allocations across 100,000 mixed operations, checked by a test that counts every `operator new` (the `std::map` ladder, by contrast, allocates) | Connection pools, game entities |
| Hot fields first, one 64-byte cache line per order | Field order looks cosmetic | Not measured separately | Telemetry samples, embeddings metadata |
| Open-addressing hash map for order-id lookup | `std::unordered_map` is the default | 4.5x the operations per second of `std::unordered_map` | Session tables, dedup caches |
| Events into a reusable buffer instead of callbacks | Callbacks are idiomatic | Not measured separately | Logging pipelines, UI event systems |
| Batch the Python-to-C++ boundary | One call per message reads naturally | 116 ns per message batched vs 3,690 ns one call each (3,574 ns overhead per call) | Model inference, vector search |
| Integer ticks, never floating-point prices | Doubles look convenient | Exact price equality by construction | Money in billing and ledgers |
| Percentiles, not averages, for latency | Averages are easy to report | Every latency above is a percentile | API SLOs, LLM time to first token |
| Reference implementation as a test oracle | Writing code twice feels wasteful | 1 million random messages: C++ and Python books agree | Validating any optimized rewrite |

## Glossary
- **Order book**: all resting buy and sell orders, sorted by price, then time.
- **Bid / ask**: the best price someone will buy at / sell at. **Spread**: the gap.
- **Tick**: the smallest price step (one cent here).
- **Price-time priority**: better prices trade first; at the same price, earlier orders do.
- **Queue position**: how much is ahead of your order at your price.
- **Market maker**: a trader who posts both a bid and an ask.
- **Inventory**: shares currently held (negative when short).
- **Adverse selection**: losing to better-informed traders right after you trade.
- **Latency percentile**: p99 means 99 out of 100 operations were at least this fast.

## Run it yourself
```
uv sync --extra test        # builds the C++ extension and installs Python deps
make test                   # Python tests (C++ tests: cmake --preset debug && ctest --preset debug)
make bench                  # C++ benchmarks -> reports/bench.json, reports/bench.md
make report                 # replay, strategies, figures, summary.json, README.md
```
To use real data, put a LOBSTER message file and its order-book file (10 levels
recommended) in `data/lobster/` and run `make report` again.

## Limitations and what I would do next
One day of data; no exchange fees or rebates; no latency; our quotes never move the
replayed market (no market impact); hidden orders are only partly visible; fills are
capped by the size of each message that triggers them. Next: multi-day LOBSTER data,
fee schedules, and a reinforcement learning market maker built on the same engine.

## Questions this project prepares me to answer
How would you design an order book? Why is `std::map` slow here? What is adverse
selection and how do you measure it? Why does a market maker skew quotes when
holding inventory?
