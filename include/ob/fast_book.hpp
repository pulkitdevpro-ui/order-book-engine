#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "ob/types.hpp"

namespace ob {

// Performance-oriented limit order book with the exact same semantics as ReferenceBook.
//
//  * Price levels live in a flat array indexed by (price - min_price): O(1) level lookup, no
//    tree walking, no per-level allocation.
//  * Orders live in a pre-allocated pool and are chained into per-level FIFO queues with
//    intrusive prev/next indices, so add/cancel/match never touch the heap.
//  * The best bid / best ask indices are cached; they are only rescanned when a level empties.
//
// The bounded price range (BookConfig) is what makes the flat array possible, and doubles as
// a safety limit: prices outside the range are rejected up front.
class FastBook {
public:
    explicit FastBook(BookConfig cfg = {});

    void add(const NewOrder& order, Events& out);
    void cancel(OrderId id, Events& out);
    void modify(OrderId id, Price new_price, Qty new_qty, Events& out);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    std::vector<LevelInfo> depth(Side side, std::size_t max_levels) const;
    std::size_t order_count() const { return live_; }
    Qty resting_qty() const;
    const BookConfig& config() const { return cfg_; }
    std::string check_invariants() const;

private:
    static constexpr std::uint32_t kNil = 0xFFFFFFFFu;

    struct Node {
        OrderId id = 0;
        Qty qty = 0;
        Price price = 0;
        std::uint32_t prev = kNil;
        std::uint32_t next = kNil;  // doubles as the free-list link
        Side side = Side::Buy;
    };
    struct Level {
        std::uint32_t head = kNil;
        std::uint32_t tail = kNil;
        std::uint32_t count = 0;
        Qty total = 0;
    };

    std::size_t idx(Price p) const { return static_cast<std::size_t>(p - cfg_.min_price); }
    std::vector<Level>& levels(Side s) { return s == Side::Buy ? bids_ : asks_; }
    const std::vector<Level>& levels(Side s) const { return s == Side::Buy ? bids_ : asks_; }

    std::uint32_t alloc();
    void rest(Side side, OrderId id, Price price, Qty qty);
    void remove(std::uint32_t slot);
    void refresh_best(Side side);
    bool crosses(Side side, Price price) const;
    Qty available(Side taker, Price limit, Qty need) const;
    Qty match(Side taker, OrderId id, Price limit, bool market, Qty qty, Events& out);
    void process_limit(Side side, OrderId id, Price price, Qty qty, Events& out);

    BookConfig cfg_;
    std::vector<Level> bids_;
    std::vector<Level> asks_;
    std::vector<Node> pool_;
    std::uint32_t free_head_ = kNil;
    std::unordered_map<OrderId, std::uint32_t> index_;
    std::size_t live_ = 0;
    std::int64_t best_bid_ = -1;  // level index, or -1 when the side is empty
    std::int64_t best_ask_ = -1;
};

}  // namespace ob
