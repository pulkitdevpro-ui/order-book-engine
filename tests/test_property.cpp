// Randomised tests: structural invariants, quantity conservation, and differential testing of
// the fast book against the reference book on identical operation streams.
#include <gtest/gtest.h>

#include <random>

#include "ob/fast_book.hpp"
#include "ob/reference_book.hpp"

using namespace ob;

namespace {

BookConfig fuzz_config() {
    BookConfig c;
    c.min_price = 1;
    c.max_price = 400;
    c.max_orders = 300;  // small on purpose so BookFull is exercised
    c.max_qty = 50;
    return c;
}

enum class Op { Add, Cancel, Modify };

struct Step {
    Op op;
    NewOrder order;  // for Add
    OrderId id = 0;  // for Cancel / Modify
    Price price = 0;
    Qty qty = 0;
};

// Generates a reproducible stream that includes plenty of garbage (unknown ids, zero
// quantities, out-of-range prices, duplicate ids) alongside realistic traffic.
std::vector<Step> generate(std::uint64_t seed, std::size_t n, bool with_modify) {
    std::mt19937_64 rng(seed);
    auto pick = [&](std::uint64_t lo, std::uint64_t hi) {
        return std::uniform_int_distribution<std::uint64_t>(lo, hi)(rng);
    };
    std::vector<Step> steps;
    OrderId next_id = 1;
    for (std::size_t i = 0; i < n; ++i) {
        const auto roll = pick(0, 99);
        Step s{};
        if (roll < 62) {
            s.op = Op::Add;
            s.order.id = pick(0, 99) < 3 && next_id > 5 ? pick(1, next_id - 1) : next_id++;
            s.order.side = pick(0, 1) ? Side::Buy : Side::Sell;
            const auto t = pick(0, 99);
            s.order.type = t < 70   ? OrderType::Limit
                           : t < 80 ? OrderType::Market
                           : t < 88 ? OrderType::IOC
                           : t < 94 ? OrderType::FOK
                                    : OrderType::PostOnly;
            s.order.price = static_cast<Price>(190 + pick(0, 20));
            s.order.qty = pick(0, 99) < 2 ? 0 : pick(1, 30);
            if (pick(0, 99) < 1) s.order.price = pick(0, 1) ? 0 : 5000;  // out of range
        } else if (roll < 90 || !with_modify) {
            s.op = Op::Cancel;
            s.id = next_id > 1 ? pick(1, next_id) : 1;
        } else {
            s.op = Op::Modify;
            s.id = next_id > 1 ? pick(1, next_id) : 1;
            s.price = static_cast<Price>(190 + pick(0, 20));
            s.qty = pick(0, 99) < 3 ? 0 : pick(1, 40);
        }
        steps.push_back(s);
    }
    return steps;
}

template <class Book>
void apply(Book& book, const Step& s, Events& out) {
    switch (s.op) {
        case Op::Add: book.add(s.order, out); break;
        case Op::Cancel: book.cancel(s.id, out); break;
        case Op::Modify: book.modify(s.id, s.price, s.qty, out); break;
    }
}

}  // namespace

template <class Book>
class PropertyTest : public ::testing::Test {};
using BookTypes = ::testing::Types<ReferenceBook, FastBook>;
TYPED_TEST_SUITE(PropertyTest, BookTypes);

TYPED_TEST(PropertyTest, InvariantsHoldAfterEveryOperation) {
    TypeParam book(fuzz_config());
    Events ev;
    const auto steps = generate(12345, 100'000, /*with_modify=*/true);
    for (std::size_t i = 0; i < steps.size(); ++i) {
        ev.clear();
        apply(book, steps[i], ev);
        ASSERT_EQ(book.check_invariants(), "") << "after operation " << i;
        ASSERT_LE(book.order_count(), fuzz_config().max_orders);
        const auto bid = book.best_bid();
        const auto ask = book.best_ask();
        if (bid && ask) {
            ASSERT_LT(*bid, *ask) << "crossed book after operation " << i;
        }
    }
}

TYPED_TEST(PropertyTest, QuantityIsConserved) {
    // accepted = resting + 2 * traded + cancelled
    // (each traded unit is consumed from both a taker and a maker). Modify is excluded because
    // it changes an order's quantity by design.
    TypeParam book(fuzz_config());
    Events ev;
    Qty accepted = 0, traded = 0, cancelled = 0;
    for (const auto& s : generate(777, 100'000, /*with_modify=*/false)) {
        ev.clear();
        apply(book, s, ev);
        for (const auto& e : ev) {
            if (e.type == EventType::Accepted) accepted += e.qty;
            if (e.type == EventType::Trade) traded += e.qty;
            if (e.type == EventType::Cancelled) cancelled += e.qty;
        }
    }
    EXPECT_GT(traded, 0u);
    EXPECT_EQ(accepted, book.resting_qty() + 2 * traded + cancelled);
}

TEST(Differential, FastBookMatchesReferenceBookExactly) {
    for (const std::uint64_t seed : {1ull, 2ull, 3ull, 99ull, 2024ull}) {
        ReferenceBook ref(fuzz_config());
        FastBook fast(fuzz_config());
        Events a, b;
        const auto steps = generate(seed, 60'000, /*with_modify=*/true);
        for (std::size_t i = 0; i < steps.size(); ++i) {
            a.clear();
            b.clear();
            apply(ref, steps[i], a);
            apply(fast, steps[i], b);
            ASSERT_EQ(a, b) << "seed " << seed << ", event streams diverged at operation " << i;
            ASSERT_EQ(ref.best_bid(), fast.best_bid()) << "seed " << seed << " op " << i;
            ASSERT_EQ(ref.best_ask(), fast.best_ask()) << "seed " << seed << " op " << i;
            if (i % 250 == 0) {
                ASSERT_EQ(ref.depth(Side::Buy, 1000), fast.depth(Side::Buy, 1000));
                ASSERT_EQ(ref.depth(Side::Sell, 1000), fast.depth(Side::Sell, 1000));
                ASSERT_EQ(ref.order_count(), fast.order_count());
            }
        }
    }
}
