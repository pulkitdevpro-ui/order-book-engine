// Every behavioural test runs against BOTH implementations (typed tests), so the reference
// book and the fast book are held to the same specification.
#include <gtest/gtest.h>

#include "ob/fast_book.hpp"
#include "ob/reference_book.hpp"

using namespace ob;

namespace {

BookConfig small_config() {
    BookConfig c;
    c.min_price = 1;
    c.max_price = 1000;
    c.max_orders = 64;
    c.max_qty = 10'000;
    return c;
}

NewOrder order(OrderId id, Side side, Price px, Qty qty, OrderType t = OrderType::Limit) {
    return NewOrder{id, side, t, px, qty};
}

}  // namespace

template <class Book>
class BookTest : public ::testing::Test {
protected:
    BookTest() : book(small_config()) {}

    Events add(const NewOrder& o) {
        Events ev;
        book.add(o, ev);
        EXPECT_EQ(book.check_invariants(), "");
        return ev;
    }
    Events cancel(OrderId id) {
        Events ev;
        book.cancel(id, ev);
        EXPECT_EQ(book.check_invariants(), "");
        return ev;
    }
    Events modify(OrderId id, Price px, Qty qty) {
        Events ev;
        book.modify(id, px, qty, ev);
        EXPECT_EQ(book.check_invariants(), "");
        return ev;
    }
    static std::vector<Event> trades(const Events& ev) {
        std::vector<Event> t;
        for (const auto& e : ev)
            if (e.type == EventType::Trade) t.push_back(e);
        return t;
    }

    Book book;
};

using BookTypes = ::testing::Types<ReferenceBook, FastBook>;
TYPED_TEST_SUITE(BookTest, BookTypes);

TYPED_TEST(BookTest, RestsNonCrossingOrders) {
    auto ev = this->add(order(1, Side::Buy, 100, 10));
    ASSERT_EQ(ev.size(), 1u);
    EXPECT_EQ(ev[0], make_accepted(1, 100, 10));
    this->add(order(2, Side::Sell, 105, 5));
    EXPECT_EQ(this->book.best_bid(), 100);
    EXPECT_EQ(this->book.best_ask(), 105);
    EXPECT_EQ(this->book.order_count(), 2u);
}

TYPED_TEST(BookTest, TradesAtMakerPriceNotTakerPrice) {
    this->add(order(1, Side::Sell, 100, 10));
    auto ev = this->add(order(2, Side::Buy, 110, 4));  // willing to pay 110, gets 100
    auto t = this->trades(ev);
    ASSERT_EQ(t.size(), 1u);
    EXPECT_EQ(t[0], make_trade(2, 1, 100, 4));
    EXPECT_EQ(this->book.depth(Side::Sell, 5), (std::vector<LevelInfo>{{100, 6, 1}}));
    EXPECT_FALSE(this->book.best_bid().has_value());  // taker fully filled, nothing rests
}

TYPED_TEST(BookTest, PricePriorityBestPriceFirst) {
    this->add(order(1, Side::Sell, 102, 5));
    this->add(order(2, Side::Sell, 100, 5));
    this->add(order(3, Side::Sell, 101, 5));
    auto t = this->trades(this->add(order(4, Side::Buy, 105, 12)));
    ASSERT_EQ(t.size(), 3u);
    EXPECT_EQ(t[0], make_trade(4, 2, 100, 5));
    EXPECT_EQ(t[1], make_trade(4, 3, 101, 5));
    EXPECT_EQ(t[2], make_trade(4, 1, 102, 2));
    EXPECT_EQ(this->book.depth(Side::Sell, 5), (std::vector<LevelInfo>{{102, 3, 1}}));
}

TYPED_TEST(BookTest, TimePriorityFifoWithinLevel) {
    this->add(order(1, Side::Buy, 100, 5));
    this->add(order(2, Side::Buy, 100, 5));
    this->add(order(3, Side::Buy, 100, 5));
    auto t = this->trades(this->add(order(4, Side::Sell, 100, 7)));
    ASSERT_EQ(t.size(), 2u);
    EXPECT_EQ(t[0], make_trade(4, 1, 100, 5));  // oldest first
    EXPECT_EQ(t[1], make_trade(4, 2, 100, 2));
}

TYPED_TEST(BookTest, PartiallyFilledRemainderRestsOnBook) {
    this->add(order(1, Side::Sell, 100, 3));
    this->add(order(2, Side::Buy, 100, 10));
    EXPECT_FALSE(this->book.best_ask().has_value());
    EXPECT_EQ(this->book.depth(Side::Buy, 5), (std::vector<LevelInfo>{{100, 7, 1}}));
}

TYPED_TEST(BookTest, CancelRemovesOrderAndCleansLevel) {
    this->add(order(1, Side::Buy, 100, 5));
    auto ev = this->cancel(1);
    ASSERT_EQ(ev.size(), 1u);
    EXPECT_EQ(ev[0], make_cancelled(1, 5));
    EXPECT_FALSE(this->book.best_bid().has_value());
    EXPECT_EQ(this->book.order_count(), 0u);
    EXPECT_EQ(this->cancel(1)[0], make_rejected(1, RejectReason::UnknownOrder));
}

TYPED_TEST(BookTest, CancelMiddleOrderKeepsQueueIntact) {
    this->add(order(1, Side::Buy, 100, 1));
    this->add(order(2, Side::Buy, 100, 2));
    this->add(order(3, Side::Buy, 100, 3));
    this->cancel(2);
    auto t = this->trades(this->add(order(4, Side::Sell, 100, 4)));
    ASSERT_EQ(t.size(), 2u);
    EXPECT_EQ(t[0], make_trade(4, 1, 100, 1));
    EXPECT_EQ(t[1], make_trade(4, 3, 100, 3));
}

TYPED_TEST(BookTest, BestPriceUpdatesWhenTopLevelEmpties) {
    this->add(order(1, Side::Sell, 100, 1));
    this->add(order(2, Side::Sell, 103, 1));
    this->add(order(3, Side::Buy, 100, 1));  // consumes the 100 level
    EXPECT_EQ(this->book.best_ask(), 103);
    this->cancel(2);
    EXPECT_FALSE(this->book.best_ask().has_value());
}

TYPED_TEST(BookTest, RejectsInvalidInput) {
    EXPECT_EQ(this->add(order(0, Side::Buy, 100, 1))[0], make_rejected(0, RejectReason::InvalidId));
    EXPECT_EQ(this->add(order(1, Side::Buy, 100, 0))[0], make_rejected(1, RejectReason::InvalidQty));
    EXPECT_EQ(this->add(order(2, Side::Buy, 100, 10'001))[0],
              make_rejected(2, RejectReason::InvalidQty));
    EXPECT_EQ(this->add(order(3, Side::Buy, 0, 1))[0], make_rejected(3, RejectReason::InvalidPrice));
    EXPECT_EQ(this->add(order(4, Side::Buy, 1001, 1))[0],
              make_rejected(4, RejectReason::InvalidPrice));
    EXPECT_EQ(this->add(order(5, Side::Buy, -5, 1))[0], make_rejected(5, RejectReason::InvalidPrice));
    EXPECT_EQ(this->book.order_count(), 0u);
}

TYPED_TEST(BookTest, RejectsDuplicateLiveId) {
    this->add(order(1, Side::Buy, 100, 1));
    EXPECT_EQ(this->add(order(1, Side::Sell, 200, 1))[0],
              make_rejected(1, RejectReason::DuplicateId));
    EXPECT_EQ(this->book.order_count(), 1u);
}

TYPED_TEST(BookTest, RejectsWhenBookIsFull) {
    for (OrderId i = 1; i <= 64; ++i) this->add(order(i, Side::Buy, 100, 1));
    EXPECT_EQ(this->add(order(65, Side::Buy, 100, 1))[0], make_rejected(65, RejectReason::BookFull));
    this->cancel(1);
    EXPECT_EQ(this->add(order(65, Side::Buy, 100, 1))[0], make_accepted(65, 100, 1));
}

TYPED_TEST(BookTest, MarketOrderSweepsLevelsAndCancelsRemainder) {
    this->add(order(1, Side::Sell, 100, 5));
    this->add(order(2, Side::Sell, 200, 5));
    auto ev = this->add(order(3, Side::Buy, 0, 12, OrderType::Market));
    auto t = this->trades(ev);
    ASSERT_EQ(t.size(), 2u);
    EXPECT_EQ(ev.back(), make_cancelled(3, 2));  // 2 unfilled, never rests
    EXPECT_EQ(this->book.order_count(), 0u);
}

TYPED_TEST(BookTest, MarketOrderOnEmptyBookIsCancelled) {
    auto ev = this->add(order(1, Side::Sell, 0, 5, OrderType::Market));
    ASSERT_EQ(ev.size(), 2u);
    EXPECT_EQ(ev[1], make_cancelled(1, 5));
}

TYPED_TEST(BookTest, IocFillsWhatItCanAndCancelsTheRest) {
    this->add(order(1, Side::Sell, 100, 3));
    auto ev = this->add(order(2, Side::Buy, 100, 10, OrderType::IOC));
    EXPECT_EQ(this->trades(ev).size(), 1u);
    EXPECT_EQ(ev.back(), make_cancelled(2, 7));
    EXPECT_FALSE(this->book.best_bid().has_value());  // IOC never rests
}

TYPED_TEST(BookTest, IocRespectsLimitPrice) {
    this->add(order(1, Side::Sell, 105, 3));
    auto ev = this->add(order(2, Side::Buy, 100, 3, OrderType::IOC));
    EXPECT_TRUE(this->trades(ev).empty());
    EXPECT_EQ(ev.back(), make_cancelled(2, 3));
}

TYPED_TEST(BookTest, FokRejectedAndBookUntouchedWhenNotFullyFillable) {
    this->add(order(1, Side::Sell, 100, 3));
    this->add(order(2, Side::Sell, 101, 3));
    auto before = this->book.depth(Side::Sell, 10);
    auto ev = this->add(order(3, Side::Buy, 101, 7, OrderType::FOK));
    ASSERT_EQ(ev.size(), 1u);
    EXPECT_EQ(ev[0], make_rejected(3, RejectReason::FokUnfillable));
    EXPECT_EQ(this->book.depth(Side::Sell, 10), before);
}

TYPED_TEST(BookTest, FokFillsAcrossLevelsWhenPossible) {
    this->add(order(1, Side::Sell, 100, 3));
    this->add(order(2, Side::Sell, 101, 3));
    auto ev = this->add(order(3, Side::Buy, 101, 5, OrderType::FOK));
    EXPECT_EQ(this->trades(ev).size(), 2u);
    EXPECT_EQ(this->book.depth(Side::Sell, 10), (std::vector<LevelInfo>{{101, 1, 1}}));
}

TYPED_TEST(BookTest, FokSellSideSymmetry) {
    this->add(order(1, Side::Buy, 100, 4));
    EXPECT_EQ(this->add(order(2, Side::Sell, 100, 5, OrderType::FOK))[0],
              make_rejected(2, RejectReason::FokUnfillable));
    EXPECT_EQ(this->trades(this->add(order(3, Side::Sell, 100, 4, OrderType::FOK))).size(), 1u);
}

TYPED_TEST(BookTest, PostOnlyRejectedIfItWouldCross) {
    this->add(order(1, Side::Sell, 100, 5));
    EXPECT_EQ(this->add(order(2, Side::Buy, 100, 1, OrderType::PostOnly))[0],
              make_rejected(2, RejectReason::WouldCross));
    EXPECT_EQ(this->add(order(3, Side::Buy, 99, 1, OrderType::PostOnly))[0],
              make_accepted(3, 99, 1));
    EXPECT_EQ(this->book.best_bid(), 99);
}

TYPED_TEST(BookTest, ModifyReduceKeepsTimePriority) {
    this->add(order(1, Side::Buy, 100, 10));
    this->add(order(2, Side::Buy, 100, 10));
    EXPECT_EQ(this->modify(1, 100, 4)[0], make_modified(1, 100, 4));
    auto t = this->trades(this->add(order(3, Side::Sell, 100, 5)));
    ASSERT_EQ(t.size(), 2u);
    EXPECT_EQ(t[0], make_trade(3, 1, 100, 4));  // order 1 is still first in the queue
    EXPECT_EQ(t[1], make_trade(3, 2, 100, 1));
}

TYPED_TEST(BookTest, ModifyIncreaseLosesTimePriority) {
    this->add(order(1, Side::Buy, 100, 5));
    this->add(order(2, Side::Buy, 100, 5));
    this->modify(1, 100, 8);
    auto t = this->trades(this->add(order(3, Side::Sell, 100, 5)));
    ASSERT_EQ(t.size(), 1u);
    EXPECT_EQ(t[0], make_trade(3, 2, 100, 5));  // order 2 is now first
}

TYPED_TEST(BookTest, ModifyPriceMovesOrderAndCanTrade) {
    this->add(order(1, Side::Sell, 105, 5));
    this->add(order(2, Side::Buy, 100, 5));
    auto ev = this->modify(2, 105, 5);  // now crosses the resting ask
    EXPECT_EQ(ev[0], make_modified(2, 105, 5));
    ASSERT_EQ(this->trades(ev).size(), 1u);
    EXPECT_EQ(this->book.order_count(), 0u);
}

TYPED_TEST(BookTest, ModifyValidation) {
    this->add(order(1, Side::Buy, 100, 5));
    EXPECT_EQ(this->modify(9, 100, 1)[0], make_rejected(9, RejectReason::UnknownOrder));
    EXPECT_EQ(this->modify(1, 100, 0)[0], make_rejected(1, RejectReason::InvalidQty));
    EXPECT_EQ(this->modify(1, 5000, 1)[0], make_rejected(1, RejectReason::InvalidPrice));
    EXPECT_EQ(this->book.depth(Side::Buy, 1), (std::vector<LevelInfo>{{100, 5, 1}}));
}

TYPED_TEST(BookTest, FilledOrderIdCanBeReusedLater) {
    this->add(order(1, Side::Sell, 100, 1));
    this->add(order(2, Side::Buy, 100, 1));  // order 1 fully filled
    EXPECT_EQ(this->add(order(1, Side::Buy, 90, 1))[0], make_accepted(1, 90, 1));
}

TYPED_TEST(BookTest, DepthAggregatesQuantityAndOrderCount) {
    this->add(order(1, Side::Buy, 100, 5));
    this->add(order(2, Side::Buy, 100, 7));
    this->add(order(3, Side::Buy, 99, 1));
    EXPECT_EQ(this->book.depth(Side::Buy, 10), (std::vector<LevelInfo>{{100, 12, 2}, {99, 1, 1}}));
    EXPECT_EQ(this->book.depth(Side::Buy, 1).size(), 1u);
}
