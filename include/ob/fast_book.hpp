#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ob/types.hpp"

namespace ob {

// Open-addressing hash map OrderId -> pool slot with linear probing and backward-shift
// deletion. Allocated once at construction, so inserts and erases never touch the heap
// (std::unordered_map allocates a node per insert). Key 0 is reserved as "empty", which is
// safe because order id 0 is rejected as invalid.
class IdMap {
public:
    static constexpr std::uint32_t kNotFound = 0xFFFFFFFFu;

    explicit IdMap(std::size_t max_entries) {
        std::size_t cap = 16;
        while (cap < max_entries * 2) cap <<= 1;  // load factor <= 0.5
        mask_ = cap - 1;
        table_.assign(cap, Entry{});
    }

    std::uint32_t find(OrderId key) const {
        for (std::size_t i = home(key);; i = (i + 1) & mask_) {
            if (table_[i].key == key) return table_[i].value;
            if (table_[i].key == 0) return kNotFound;
        }
    }
    void insert(OrderId key, std::uint32_t value) {
        std::size_t i = home(key);
        while (table_[i].key != 0) i = (i + 1) & mask_;
        table_[i] = Entry{key, value};
        ++size_;
    }
    void erase(OrderId key) {
        std::size_t i = home(key);
        while (table_[i].key != key) i = (i + 1) & mask_;
        std::size_t j = i;
        for (;;) {
            j = (j + 1) & mask_;
            if (table_[j].key == 0) break;
            const std::size_t k = home(table_[j].key);
            // Entry j may move into the hole at i unless its home slot k lies in (i, j].
            const bool stays = i <= j ? (i < k && k <= j) : (i < k || k <= j);
            if (stays) continue;
            table_[i] = table_[j];
            i = j;
        }
        table_[i].key = 0;
        --size_;
    }
    std::size_t size() const { return size_; }

private:
    struct Entry {
        OrderId key = 0;
        std::uint32_t value = 0;
    };
    std::size_t home(OrderId key) const {
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 20) & mask_;
    }

    std::vector<Entry> table_;
    std::size_t mask_ = 0;
    std::size_t size_ = 0;
};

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
    IdMap ids_;
    std::size_t live_ = 0;
    std::int64_t best_bid_ = -1;  // level index, or -1 when the side is empty
    std::int64_t best_ask_ = -1;
};

}  // namespace ob
