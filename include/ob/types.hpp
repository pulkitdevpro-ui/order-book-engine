#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ob {

// Prices are integer ticks (never floating point): exact comparison, no rounding bugs.
using Price = std::int64_t;
using Qty = std::uint64_t;
using OrderId = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };

enum class OrderType : std::uint8_t {
    Limit,     // match what crosses, rest the remainder (GTC)
    Market,    // match at any price, cancel the remainder
    IOC,       // limit price, immediate-or-cancel: cancel the remainder
    FOK,       // fill-or-kill: execute completely or not at all
    PostOnly,  // must rest; rejected if it would cross the book
};

enum class RejectReason : std::uint8_t {
    None,
    InvalidId,
    DuplicateId,
    InvalidQty,
    InvalidPrice,
    UnknownOrder,
    WouldCross,
    FokUnfillable,
    BookFull,
};

enum class EventType : std::uint8_t { Accepted, Rejected, Trade, Cancelled, Modified };

struct NewOrder {
    OrderId id = 0;
    Side side = Side::Buy;
    OrderType type = OrderType::Limit;
    Price price = 0;  // ignored for Market
    Qty qty = 0;
};

// One output of the engine. Field use per type:
//   Accepted  id, price, qty
//   Rejected  id, reason
//   Trade     id = taker, maker, price (the maker's price), qty
//   Cancelled id, qty = quantity that was removed
//   Modified  id, price = new price, qty = new quantity
struct Event {
    EventType type = EventType::Accepted;
    OrderId id = 0;
    OrderId maker = 0;
    Price price = 0;
    Qty qty = 0;
    RejectReason reason = RejectReason::None;

    friend bool operator==(const Event&, const Event&) = default;
};
using Events = std::vector<Event>;

// Limits that bound memory and CPU use regardless of what clients send.
struct BookConfig {
    Price min_price = 1;
    Price max_price = 200'000;
    std::size_t max_orders = 1 << 18;  // maximum simultaneously resting orders
    Qty max_qty = 1'000'000'000;       // maximum quantity of a single order
};

struct LevelInfo {
    Price price = 0;
    Qty qty = 0;
    std::uint32_t orders = 0;
    friend bool operator==(const LevelInfo&, const LevelInfo&) = default;
};

inline Event make_accepted(OrderId id, Price price, Qty qty) {
    return Event{EventType::Accepted, id, 0, price, qty, RejectReason::None};
}
inline Event make_rejected(OrderId id, RejectReason why) {
    return Event{EventType::Rejected, id, 0, 0, 0, why};
}
inline Event make_trade(OrderId taker, OrderId maker, Price price, Qty qty) {
    return Event{EventType::Trade, taker, maker, price, qty, RejectReason::None};
}
inline Event make_cancelled(OrderId id, Qty qty) {
    return Event{EventType::Cancelled, id, 0, 0, qty, RejectReason::None};
}
inline Event make_modified(OrderId id, Price price, Qty qty) {
    return Event{EventType::Modified, id, 0, price, qty, RejectReason::None};
}

// Stateless validation shared by every book implementation (id, quantity, price range).
RejectReason validate(const NewOrder& order, const BookConfig& cfg);

const char* to_string(Side side);
const char* to_string(OrderType type);
const char* to_string(RejectReason reason);
std::string to_string(const Event& event);

}  // namespace ob
