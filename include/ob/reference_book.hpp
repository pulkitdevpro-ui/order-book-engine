#pragma once

#include <functional>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>

#include "ob/types.hpp"

namespace ob {

// Simple, obviously-correct limit order book built on std::map + std::list.
//
// It exists for two reasons: (1) it is the executable specification of the matching rules,
// and (2) it is the oracle that the optimised FastBook is differentially tested against.
//
// Rules: price priority, then time priority (FIFO) within a price level. Trades execute at
// the price of the resting (maker) order. Self-trade prevention is intentionally out of scope.
class ReferenceBook {
public:
    explicit ReferenceBook(BookConfig cfg = {}) : cfg_(cfg) {}

    void add(const NewOrder& order, Events& out);
    void cancel(OrderId id, Events& out);
    // Reducing quantity at the same price keeps queue priority. Any other change
    // (price change or quantity increase) removes the order and re-enters it at the back.
    void modify(OrderId id, Price new_price, Qty new_qty, Events& out);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    std::vector<LevelInfo> depth(Side side, std::size_t max_levels) const;
    std::size_t order_count() const { return index_.size(); }
    Qty resting_qty() const;
    const BookConfig& config() const { return cfg_; }

    // Returns an empty string if every structural invariant holds, otherwise a description.
    std::string check_invariants() const;

private:
    struct Resting {
        OrderId id;
        Qty qty;
    };
    using Queue = std::list<Resting>;
    struct Loc {
        Side side;
        Price price;
        Queue::iterator it;
    };

    template <class Map>
    Qty match(Map& opposite, Side taker, OrderId id, Price limit, bool market, Qty qty, Events& out);
    template <class Map>
    Qty available(const Map& opposite, Side taker, Price limit, Qty need) const;

    Qty run_match(Side taker, OrderId id, Price limit, bool market, Qty qty, Events& out);
    Qty run_available(Side taker, Price limit, Qty need) const;
    void process_limit(Side side, OrderId id, Price price, Qty qty, Events& out);
    void rest(Side side, OrderId id, Price price, Qty qty);
    bool crosses(Side side, Price price) const;

    BookConfig cfg_;
    std::map<Price, Queue, std::greater<Price>> bids_;
    std::map<Price, Queue> asks_;
    std::unordered_map<OrderId, Loc> index_;
};

}  // namespace ob
