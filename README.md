# order-book-engine

[![CI](https://github.com/pulkitdevpro-ui/order-book-engine/actions/workflows/ci.yml/badge.svg)](https://github.com/pulkitdevpro-ui/order-book-engine/actions/workflows/ci.yml)

A **limit order book matching engine** in C++20: the component at the heart of every exchange. It matches buy and sell orders by price-time priority, supports six order operations, and ships with two implementations — a simple reference book that serves as an executable specification, and an allocation-free fast book that is **differentially tested against it** on hundreds of thousands of random operations.

No dependencies besides GoogleTest (tests only).

## Why this problem

A matching engine must be both **correct** (a wrong fill is wrong money) and **fast and predictable** (tail latency matters more than the average). This project takes both seriously:

- correctness is checked by typed unit tests, structural invariants after every operation, a quantity conservation law, and differential testing;
- performance is measured with a reproducible benchmark that reports throughput and latency percentiles, including where the optimised version is *not* better.

## Matching rules

| Rule | Behaviour |
|---|---|
| Priority | Best price first; within a price level, first-in-first-out |
| Trade price | Always the **resting (maker)** order's price |
| `Limit` | Match whatever crosses, rest the remainder (GTC) |
| `Market` | Match at any price; any unfilled remainder is cancelled, never rests |
| `IOC` | Limit price, immediate-or-cancel: remainder cancelled |
| `FOK` | Fill completely or reject; the book is left untouched on rejection |
| `PostOnly` | Rests only; rejected if it would cross the book |
| `cancel(id)` | Removes the order |
| `modify(id, price, qty)` | Reducing quantity at the same price **keeps** queue priority; a price change or quantity increase **loses** it (re-enters at the back and may trade) |

Out of scope: self-trade prevention, iceberg/stop orders, multi-threading, persistence, networking.

## Architecture

```mermaid
flowchart LR
    C[Client / CLI / benchmark] -->|NewOrder, cancel, modify| V[validate<br/>id, qty, price range]
    V -->|rejected| E[(Events)]
    V --> B{Book}
    B --> R[ReferenceBook<br/>std::map + std::list]
    B --> F[FastBook<br/>flat levels + pool + id map]
    R --> E
    F --> E
    E -->|Accepted / Rejected / Trade / Cancelled / Modified| C
```

Every operation appends **events** to an output vector (`Accepted`, `Rejected(reason)`, `Trade`, `Cancelled`, `Modified`); this makes the books easy to test, replay and compare.

### ReferenceBook

`std::map<Price, std::list<Order>>` per side plus an `unordered_map` id index. Written for obviousness, not speed. It is the oracle.

### FastBook

- **Flat price-level array** indexed by `price - min_price`: O(1) level lookup, no tree walk.
- **Pre-allocated order pool** with intrusive doubly linked FIFO queues per level: no per-order allocation.
- **Open-addressing id map** (linear probing, backward-shift deletion) allocated once: no per-order heap node, unlike `std::unordered_map`.
- **Cached best bid/ask**, rescanned only when the top level empties.

### Design decisions

- **Integer tick prices.** No floating point: exact comparisons, no rounding bugs.
- **Bounded configuration** (`BookConfig`): price range, max resting orders, max quantity per order. This is what makes the flat array possible *and* acts as a resource limit — clients cannot make the book allocate unbounded memory or scan unbounded ranges.
- **Same events from both books.** Order of events is part of the specification, so differential testing can compare exact event streams.
- **Filled or cancelled ids can be reused;** only ids that are currently resting are rejected as duplicates.

## Correctness testing

`ctest` runs 55 tests:

- 25 behavioural tests run as **typed tests against both books** (price/time priority, partial fills, multi-level sweeps, maker-price execution, market/IOC/FOK/post-only, cancel from the middle of a queue, modify priority rules, validation, book-full, id reuse).
- **Invariants after every operation** on 100,000 random operations per book: book never crossed, no empty levels, id index consistent with levels, level totals and links correct, cached best prices correct.
- **Conservation law** on 100,000 random operations: `accepted = resting + 2 × traded + cancelled`.
- **Differential test:** `FastBook` and `ReferenceBook` receive identical streams (5 seeds × 60,000 operations including invalid input) and must emit **identical event sequences**, identical best prices, and identical full depth at checkpoints.

The whole suite also passes under **AddressSanitizer + UndefinedBehaviorSanitizer** and with `-Werror`.

## Build and run

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/ob_cli data/sample_orders.txt   # replay a command file
./build/ob_bench --ops 2000000          # benchmark
```

Sanitizer build: `cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug -DOB_SANITIZE=ON`.

If GoogleTest is not installed, CMake downloads a pinned release (v1.14.0).

### CLI command format

```
ADD <BUY|SELL> <LIMIT|MARKET|IOC|FOK|POSTONLY> <price> <qty> <id>
CANCEL <id>
MODIFY <id> <new_price> <new_qty>
DEPTH
```

Example output from `data/sample_orders.txt`:

```
> ADD BUY  LIMIT 102 12 6
  ACCEPTED  id=6 px=102 qty=12
  TRADE     taker=6 maker=4 px=101 qty=8
  TRADE     taker=6 maker=5 px=102 qty=4
> ADD BUY  POSTONLY 102 4 7
  REJECTED  id=7 reason=would cross the book
> ADD SELL FOK 98 100 9
  REJECTED  id=9 reason=cannot be filled completely
```

The CLI treats its input as untrusted: lines over 256 characters, unknown commands and non-numeric fields are reported and skipped, and any malformed line makes the process exit non-zero.

## Benchmark results

2,000,000 operations, seed 42: 80% limit adds near a drifting mid price, 15% cancels of recent orders, 5% market orders. Both books receive the identical stream and are checked to produce the same trade count. Release build (`-O3`, g++ 13.3), 4 vCPU Intel Xeon (cloud VM), Linux. Each latency sample includes roughly 20-30 ns of `steady_clock` overhead. First of three consecutive runs:

| Book | Throughput | p50 | p90 | p99 | p99.9 | max |
|---|---|---|---|---|---|---|
| ReferenceBook | 3.6 M ops/s | 121 ns | 504 ns | 1,152 ns | 2,391 ns | 25.5 ms |
| FastBook | 4.7 M ops/s | 166 ns | 298 ns | 537 ns | 860 ns | 0.17 ms |

Across the three runs, FastBook throughput was 1.1-1.3x the reference and its p99 was about 2x lower (537-592 ns vs 1,096-1,152 ns).

**Honest reading of the numbers**

- The fast book's win is mainly **tail latency**: p99 is about 2x lower and the worst case is two orders of magnitude lower, because it never allocates or rebalances a tree on the hot path. The reference book's occasional multi-millisecond outliers come from allocation and page faults.
- The **median is worse** than the reference (about 166 vs 121 ns). The likely cause is cache misses in the id hash table (a multiplicative hash scatters sequential ids across a 16 MB table), but I have not profiled it, so treat that as a hypothesis.
- This is a single-threaded measurement on a shared cloud VM, so absolute numbers are noisy; relative shapes were consistent across runs.

## How I built this

This project was built with AI coding assistants, and I want to be clear about the split of work.

- **I wrote the plan first:** the scope, the matching rules, the folder layout, and a list of rules for the AI to follow: one module at a time, never weaken or skip a test to get green, never invent benchmark numbers, integer tick prices, and bounded resources for untrusted input.
- **The AI wrote most of the code** from that plan, module by module: reference book first, then the fast book, then tests, benchmark and CLI.
- **I did not take the output on trust.** Correctness rests on checks that do not depend on the AI being right: the simple `ReferenceBook` as an oracle, differential tests that require identical event streams from both books, invariant and conservation checks after every random operation, and the full suite under ASan + UBSan and `-Werror` in CI on both g++ and clang++.
- **Benchmark numbers are from real runs** on the machine listed above, including the result where the fast book is slower (median latency).

What I learned most: writing a precise spec and an independent oracle is what makes AI-generated code safe to rely on.

## Limitations and future work

- Single-threaded; no network layer or persistence.
- No self-trade prevention, stop or iceberg orders.
- Profile the median-latency gap (candidate fixes: a cache-friendlier id index, or 32-bit price levels packed to a cache line).
- A lock-free single-producer/single-consumer input queue and a binary protocol (FIX/ITCH-style) parser.

## Disclaimer

Educational project. Not production trading infrastructure and not financial advice.

## License

MIT
