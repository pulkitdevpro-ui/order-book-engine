// Latency / throughput benchmark: replays the same pre-generated operation stream through the
// reference book and the fast book and reports percentiles.
//
// Usage: ob_bench [--ops N] [--seed S]
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "ob/fast_book.hpp"
#include "ob/reference_book.hpp"

using namespace ob;
using Clock = std::chrono::steady_clock;

namespace {

enum class Kind : std::uint8_t { Add, Cancel };

struct Op {
    Kind kind;
    NewOrder order;
    OrderId id;
};

// Realistic-ish flow around a drifting mid price: 80% limit adds near the touch, 15% cancels
// of recent orders, 5% market orders (which sweep liquidity and generate trades).
std::vector<Op> generate(std::size_t n, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<Op> ops;
    ops.reserve(n);
    Price mid = 100'000;
    OrderId next_id = 1;
    for (std::size_t i = 0; i < n; ++i) {
        const auto roll = rng() % 100;
        if (rng() % 64 == 0) mid += static_cast<Price>(rng() % 5) - 2;
        if (roll < 80) {
            const Side side = rng() & 1 ? Side::Buy : Side::Sell;
            const auto offset = static_cast<Price>(rng() % 40);
            // Buys rest below mid, sells above; a few cross the spread and trade.
            const Price px = side == Side::Buy ? mid - offset + 3 : mid + offset - 3;
            ops.push_back({Kind::Add, {next_id++, side, OrderType::Limit, px, 1 + rng() % 100}, 0});
        } else if (roll < 95 && next_id > 1) {
            const OrderId lo = next_id > 5000 ? next_id - 5000 : 1;
            ops.push_back({Kind::Cancel, {}, lo + rng() % (next_id - lo)});
        } else {
            const Side side = rng() & 1 ? Side::Buy : Side::Sell;
            ops.push_back({Kind::Add, {next_id++, side, OrderType::Market, 0, 1 + rng() % 200}, 0});
        }
    }
    return ops;
}

struct Result {
    std::string name;
    double seconds;
    std::vector<std::uint32_t> ns;
    std::size_t trades = 0, rejects = 0, resting = 0;
};

template <class Book>
Result run(const char* name, const std::vector<Op>& ops, const BookConfig& cfg) {
    Book book(cfg);
    Events ev;
    ev.reserve(256);
    Result r;
    r.name = name;
    r.ns.reserve(ops.size());

    // Warm-up on a throw-away book so caches / branch predictors are primed.
    {
        Book warm(cfg);
        for (std::size_t i = 0; i < std::min<std::size_t>(ops.size(), 50'000); ++i) {
            ev.clear();
            if (ops[i].kind == Kind::Add) warm.add(ops[i].order, ev);
            else warm.cancel(ops[i].id, ev);
        }
    }

    const auto begin = Clock::now();
    for (const Op& op : ops) {
        ev.clear();
        const auto t0 = Clock::now();
        if (op.kind == Kind::Add) book.add(op.order, ev);
        else book.cancel(op.id, ev);
        const auto t1 = Clock::now();
        r.ns.push_back(static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()));
        for (const auto& e : ev) {
            if (e.type == EventType::Trade) ++r.trades;
            if (e.type == EventType::Rejected) ++r.rejects;
        }
    }
    r.seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    r.resting = book.order_count();
    return r;
}

double percentile(std::vector<std::uint32_t>& sorted, double p) {
    const auto idx = static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1));
    return sorted[idx];
}

void report(Result& r, std::size_t ops) {
    std::vector<std::uint32_t> sorted = r.ns;
    std::sort(sorted.begin(), sorted.end());
    std::printf("%-15s %8.2f M ops/s | p50 %6.0f ns | p90 %6.0f ns | p99 %7.0f ns | p99.9 %8.0f ns | max %9u ns\n",
                r.name.c_str(), static_cast<double>(ops) / r.seconds / 1e6, percentile(sorted, 0.50),
                percentile(sorted, 0.90), percentile(sorted, 0.99), percentile(sorted, 0.999),
                sorted.back());
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t n = 2'000'000;
    std::uint64_t seed = 42;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--ops") && i + 1 < argc) {
            n = std::strtoull(argv[++i], nullptr, 10);
        } else if (!std::strcmp(argv[i], "--seed") && i + 1 < argc) {
            seed = std::strtoull(argv[++i], nullptr, 10);
        } else {
            std::fprintf(stderr, "usage: ob_bench [--ops N] [--seed S]\n");
            return 2;
        }
    }
    if (n < 1000 || n > 200'000'000) {
        std::fprintf(stderr, "--ops must be between 1000 and 200000000\n");
        return 2;
    }

    BookConfig cfg;
    cfg.min_price = 1;
    cfg.max_price = 200'000;
    cfg.max_orders = 1 << 19;
    cfg.max_qty = 1'000'000;

    std::printf("order book benchmark: %zu operations, seed %llu\n", n,
                static_cast<unsigned long long>(seed));
    std::printf("mix: 80%% limit add, 15%% cancel, 5%% market order\n");
    std::printf("(each latency sample includes ~20-30 ns of steady_clock overhead)\n\n");
    const auto ops = generate(n, seed);

    auto ref = run<ReferenceBook>("ReferenceBook", ops, cfg);
    auto fast = run<FastBook>("FastBook", ops, cfg);
    report(ref, n);
    report(fast, n);
    std::printf("\ntrades: %zu | rejects (mostly cancels of already-filled orders): %zu | resting at end: %zu\n",
                fast.trades, fast.rejects, fast.resting);
    std::printf("speed-up (throughput): %.1fx\n", ref.seconds / fast.seconds);
    if (ref.trades != fast.trades || ref.resting != fast.resting) {
        std::fprintf(stderr, "ERROR: books disagree (trades %zu vs %zu)\n", ref.trades, fast.trades);
        return 1;
    }
    return 0;
}
