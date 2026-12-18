#include "ob/fast_book.hpp"

#include <algorithm>

namespace ob {

FastBook::FastBook(BookConfig cfg) : cfg_(cfg) {
    const auto levels = static_cast<std::size_t>(cfg_.max_price - cfg_.min_price + 1);
    bids_.assign(levels, Level{});
    asks_.assign(levels, Level{});
    pool_.resize(cfg_.max_orders);
    for (std::size_t i = 0; i < pool_.size(); ++i) {
        pool_[i].next = i + 1 < pool_.size() ? static_cast<std::uint32_t>(i + 1) : kNil;
    }
    free_head_ = pool_.empty() ? kNil : 0;
    index_.reserve(cfg_.max_orders);
}

std::uint32_t FastBook::alloc() {
    const std::uint32_t slot = free_head_;
    free_head_ = pool_[slot].next;
    return slot;
}

void FastBook::rest(Side side, OrderId id, Price price, Qty qty) {
    const std::uint32_t slot = alloc();
    Node& n = pool_[slot];
    n.id = id;
    n.qty = qty;
    n.price = price;
    n.side = side;
    n.next = kNil;

    const std::size_t i = idx(price);
    Level& level = levels(side)[i];
    n.prev = level.tail;
    if (level.tail != kNil) pool_[level.tail].next = slot;
    else level.head = slot;
    level.tail = slot;
    level.total += qty;
    ++level.count;

    const auto ii = static_cast<std::int64_t>(i);
    if (side == Side::Buy) {
        if (best_bid_ < 0 || ii > best_bid_) best_bid_ = ii;
    } else {
        if (best_ask_ < 0 || ii < best_ask_) best_ask_ = ii;
    }
    index_[id] = slot;
    ++live_;
}

void FastBook::refresh_best(Side side) {
    auto& lv = levels(side);
    if (side == Side::Buy) {
        std::int64_t i = best_bid_;
        while (i >= 0 && lv[static_cast<std::size_t>(i)].count == 0) --i;
        best_bid_ = i;
    } else {
        std::int64_t i = best_ask_;
        const auto n = static_cast<std::int64_t>(lv.size());
        while (i < n && lv[static_cast<std::size_t>(i)].count == 0) ++i;
        best_ask_ = i < n ? i : -1;
    }
}

void FastBook::remove(std::uint32_t slot) {
    Node& n = pool_[slot];
    const std::size_t i = idx(n.price);
    Level& level = levels(n.side)[i];
    if (n.prev != kNil) pool_[n.prev].next = n.next;
    else level.head = n.next;
    if (n.next != kNil) pool_[n.next].prev = n.prev;
    else level.tail = n.prev;
    level.total -= n.qty;
    --level.count;
    index_.erase(n.id);
    --live_;
    const Side side = n.side;
    n.next = free_head_;
    free_head_ = slot;
    if (level.count == 0) {
        const auto ii = static_cast<std::int64_t>(i);
        if ((side == Side::Buy && ii == best_bid_) || (side == Side::Sell && ii == best_ask_)) {
            refresh_best(side);
        }
    }
}

bool FastBook::crosses(Side side, Price price) const {
    if (side == Side::Buy) return best_ask_ >= 0 && cfg_.min_price + best_ask_ <= price;
    return best_bid_ >= 0 && cfg_.min_price + best_bid_ >= price;
}

Qty FastBook::available(Side taker, Price limit, Qty need) const {
    Qty total = 0;
    if (taker == Side::Buy) {
        if (best_ask_ < 0) return 0;
        const auto last = static_cast<std::int64_t>(limit - cfg_.min_price);
        for (std::int64_t i = best_ask_; i <= last && i < static_cast<std::int64_t>(asks_.size());
             ++i) {
            total += asks_[static_cast<std::size_t>(i)].total;
            if (total >= need) break;
        }
    } else {
        if (best_bid_ < 0) return 0;
        const auto last = static_cast<std::int64_t>(limit - cfg_.min_price);
        for (std::int64_t i = best_bid_; i >= last && i >= 0; --i) {
            total += bids_[static_cast<std::size_t>(i)].total;
            if (total >= need) break;
        }
    }
    return total;
}

Qty FastBook::match(Side taker, OrderId id, Price limit, bool market, Qty qty, Events& out) {
    const bool buy = taker == Side::Buy;
    std::int64_t& best = buy ? best_ask_ : best_bid_;
    auto& lv = levels(buy ? Side::Sell : Side::Buy);
    while (qty > 0 && best >= 0) {
        const Price px = cfg_.min_price + best;
        if (!market && (buy ? px > limit : px < limit)) break;
        Level& level = lv[static_cast<std::size_t>(best)];
        while (qty > 0 && level.head != kNil) {
            const std::uint32_t slot = level.head;
            Node& maker = pool_[slot];
            const Qty traded = std::min(qty, maker.qty);
            out.push_back(make_trade(id, maker.id, px, traded));
            qty -= traded;
            maker.qty -= traded;
            level.total -= traded;
            if (maker.qty == 0) remove(slot);  // may move `best` when the level empties
        }
    }
    return qty;
}

void FastBook::process_limit(Side side, OrderId id, Price price, Qty qty, Events& out) {
    const Qty remaining = match(side, id, price, false, qty, out);
    if (remaining > 0) rest(side, id, price, remaining);
}

void FastBook::add(const NewOrder& o, Events& out) {
    if (const auto why = validate(o, cfg_); why != RejectReason::None) {
        out.push_back(make_rejected(o.id, why));
        return;
    }
    if (index_.count(o.id)) {
        out.push_back(make_rejected(o.id, RejectReason::DuplicateId));
        return;
    }
    const bool may_rest = o.type == OrderType::Limit || o.type == OrderType::PostOnly;
    if (may_rest && live_ >= cfg_.max_orders) {
        out.push_back(make_rejected(o.id, RejectReason::BookFull));
        return;
    }
    if (o.type == OrderType::PostOnly && crosses(o.side, o.price)) {
        out.push_back(make_rejected(o.id, RejectReason::WouldCross));
        return;
    }
    if (o.type == OrderType::FOK && available(o.side, o.price, o.qty) < o.qty) {
        out.push_back(make_rejected(o.id, RejectReason::FokUnfillable));
        return;
    }

    out.push_back(make_accepted(o.id, o.price, o.qty));
    switch (o.type) {
        case OrderType::Limit:
        case OrderType::PostOnly:
            process_limit(o.side, o.id, o.price, o.qty, out);
            break;
        case OrderType::Market:
        case OrderType::IOC:
        case OrderType::FOK: {
            const Qty left = match(o.side, o.id, o.price, o.type == OrderType::Market, o.qty, out);
            if (left > 0) out.push_back(make_cancelled(o.id, left));
            break;
        }
    }
}

void FastBook::cancel(OrderId id, Events& out) {
    const auto found = index_.find(id);
    if (found == index_.end()) {
        out.push_back(make_rejected(id, RejectReason::UnknownOrder));
        return;
    }
    const std::uint32_t slot = found->second;
    out.push_back(make_cancelled(id, pool_[slot].qty));
    remove(slot);
}

void FastBook::modify(OrderId id, Price new_price, Qty new_qty, Events& out) {
    const auto found = index_.find(id);
    if (found == index_.end()) {
        out.push_back(make_rejected(id, RejectReason::UnknownOrder));
        return;
    }
    if (new_qty == 0 || new_qty > cfg_.max_qty) {
        out.push_back(make_rejected(id, RejectReason::InvalidQty));
        return;
    }
    if (new_price < cfg_.min_price || new_price > cfg_.max_price) {
        out.push_back(make_rejected(id, RejectReason::InvalidPrice));
        return;
    }
    const std::uint32_t slot = found->second;
    Node& n = pool_[slot];
    if (new_price == n.price && new_qty <= n.qty) {
        levels(n.side)[idx(n.price)].total -= n.qty - new_qty;
        n.qty = new_qty;
        out.push_back(make_modified(id, new_price, new_qty));
        return;
    }
    const Side side = n.side;
    remove(slot);
    out.push_back(make_modified(id, new_price, new_qty));
    process_limit(side, id, new_price, new_qty, out);
}

std::optional<Price> FastBook::best_bid() const {
    return best_bid_ < 0 ? std::nullopt : std::optional<Price>(cfg_.min_price + best_bid_);
}

std::optional<Price> FastBook::best_ask() const {
    return best_ask_ < 0 ? std::nullopt : std::optional<Price>(cfg_.min_price + best_ask_);
}

std::vector<LevelInfo> FastBook::depth(Side side, std::size_t max_levels) const {
    std::vector<LevelInfo> out;
    const auto& lv = levels(side);
    if (side == Side::Buy) {
        for (std::int64_t i = best_bid_; i >= 0 && out.size() < max_levels; --i) {
            const Level& l = lv[static_cast<std::size_t>(i)];
            if (l.count) out.push_back(LevelInfo{cfg_.min_price + i, l.total, l.count});
        }
    } else if (best_ask_ >= 0) {
        for (auto i = static_cast<std::size_t>(best_ask_); i < lv.size() && out.size() < max_levels;
             ++i) {
            const Level& l = lv[i];
            if (l.count) {
                out.push_back(LevelInfo{cfg_.min_price + static_cast<Price>(i), l.total, l.count});
            }
        }
    }
    return out;
}

Qty FastBook::resting_qty() const {
    Qty total = 0;
    for (const Level& l : bids_) total += l.total;
    for (const Level& l : asks_) total += l.total;
    return total;
}

std::string FastBook::check_invariants() const {
    if (best_bid_ >= 0 && best_ask_ >= 0 && best_bid_ >= best_ask_) return "book is crossed";
    std::size_t orders = 0;
    auto check = [&](const std::vector<Level>& lv, Side side) -> std::string {
        std::int64_t best = -1;
        for (std::size_t i = 0; i < lv.size(); ++i) {
            const Level& l = lv[i];
            std::uint32_t count = 0;
            Qty total = 0;
            std::uint32_t prev = kNil;
            for (std::uint32_t s = l.head; s != kNil; s = pool_[s].next) {
                const Node& n = pool_[s];
                if (n.prev != prev) return "broken prev link";
                if (n.side != side || idx(n.price) != i) return "node stored on wrong level";
                if (n.qty == 0) return "resting order with zero quantity";
                const auto f = index_.find(n.id);
                if (f == index_.end() || f->second != s) return "id index disagrees with book";
                total += n.qty;
                ++count;
                prev = s;
            }
            if (l.tail != prev) return "broken tail link";
            if (count != l.count) return "level count mismatch";
            if (total != l.total) return "level total mismatch";
            orders += count;
            if (count > 0) {
                if (side == Side::Sell && best < 0) best = static_cast<std::int64_t>(i);
                if (side == Side::Buy) best = static_cast<std::int64_t>(i);
            }
        }
        if (best != (side == Side::Buy ? best_bid_ : best_ask_)) return "cached best price is stale";
        return {};
    };
    if (auto e = check(bids_, Side::Buy); !e.empty()) return e;
    if (auto e = check(asks_, Side::Sell); !e.empty()) return e;
    if (orders != live_ || orders != index_.size()) return "live order count mismatch";
    return {};
}

}  // namespace ob
