#include "ob/reference_book.hpp"

#include <algorithm>

namespace ob {

template <class Map>
Qty ReferenceBook::match(Map& opposite, Side taker, OrderId id, Price limit, bool market, Qty qty,
                         Events& out) {
    while (qty > 0 && !opposite.empty()) {
        auto level = opposite.begin();
        const Price px = level->first;
        if (!market && (taker == Side::Buy ? px > limit : px < limit)) break;
        Queue& queue = level->second;
        while (qty > 0 && !queue.empty()) {
            Resting& maker = queue.front();
            const Qty traded = std::min(qty, maker.qty);
            out.push_back(make_trade(id, maker.id, px, traded));
            qty -= traded;
            maker.qty -= traded;
            if (maker.qty == 0) {
                index_.erase(maker.id);
                queue.pop_front();
            }
        }
        if (queue.empty()) opposite.erase(level);
    }
    return qty;
}

template <class Map>
Qty ReferenceBook::available(const Map& opposite, Side taker, Price limit, Qty need) const {
    Qty total = 0;
    for (const auto& [px, queue] : opposite) {
        if (taker == Side::Buy ? px > limit : px < limit) break;
        for (const Resting& r : queue) {
            total += r.qty;
            if (total >= need) return total;
        }
    }
    return total;
}

Qty ReferenceBook::run_match(Side taker, OrderId id, Price limit, bool market, Qty qty,
                             Events& out) {
    return taker == Side::Buy ? match(asks_, taker, id, limit, market, qty, out)
                              : match(bids_, taker, id, limit, market, qty, out);
}

Qty ReferenceBook::run_available(Side taker, Price limit, Qty need) const {
    return taker == Side::Buy ? available(asks_, taker, limit, need)
                              : available(bids_, taker, limit, need);
}

bool ReferenceBook::crosses(Side side, Price price) const {
    if (side == Side::Buy) return !asks_.empty() && asks_.begin()->first <= price;
    return !bids_.empty() && bids_.begin()->first >= price;
}

void ReferenceBook::rest(Side side, OrderId id, Price price, Qty qty) {
    Queue& queue = side == Side::Buy ? bids_[price] : asks_[price];
    queue.push_back(Resting{id, qty});
    index_[id] = Loc{side, price, std::prev(queue.end())};
}

void ReferenceBook::process_limit(Side side, OrderId id, Price price, Qty qty, Events& out) {
    const Qty remaining = run_match(side, id, price, false, qty, out);
    if (remaining > 0) rest(side, id, price, remaining);
}

void ReferenceBook::add(const NewOrder& o, Events& out) {
    if (const auto why = validate(o, cfg_); why != RejectReason::None) {
        out.push_back(make_rejected(o.id, why));
        return;
    }
    if (index_.count(o.id)) {
        out.push_back(make_rejected(o.id, RejectReason::DuplicateId));
        return;
    }
    const bool may_rest = o.type == OrderType::Limit || o.type == OrderType::PostOnly;
    if (may_rest && index_.size() >= cfg_.max_orders) {
        out.push_back(make_rejected(o.id, RejectReason::BookFull));
        return;
    }
    if (o.type == OrderType::PostOnly && crosses(o.side, o.price)) {
        out.push_back(make_rejected(o.id, RejectReason::WouldCross));
        return;
    }
    if (o.type == OrderType::FOK && run_available(o.side, o.price, o.qty) < o.qty) {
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
            const Qty left =
                run_match(o.side, o.id, o.price, o.type == OrderType::Market, o.qty, out);
            if (left > 0) out.push_back(make_cancelled(o.id, left));
            break;
        }
    }
}

void ReferenceBook::cancel(OrderId id, Events& out) {
    const auto found = index_.find(id);
    if (found == index_.end()) {
        out.push_back(make_rejected(id, RejectReason::UnknownOrder));
        return;
    }
    const Loc loc = found->second;
    out.push_back(make_cancelled(id, loc.it->qty));
    if (loc.side == Side::Buy) {
        auto level = bids_.find(loc.price);
        level->second.erase(loc.it);
        if (level->second.empty()) bids_.erase(level);
    } else {
        auto level = asks_.find(loc.price);
        level->second.erase(loc.it);
        if (level->second.empty()) asks_.erase(level);
    }
    index_.erase(found);
}

void ReferenceBook::modify(OrderId id, Price new_price, Qty new_qty, Events& out) {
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
    const Loc loc = found->second;
    if (new_price == loc.price && new_qty <= loc.it->qty) {
        loc.it->qty = new_qty;  // in-place reduction keeps time priority
        out.push_back(make_modified(id, new_price, new_qty));
        return;
    }
    // Priority is lost: remove silently, announce the modification, then re-enter.
    if (loc.side == Side::Buy) {
        auto level = bids_.find(loc.price);
        level->second.erase(loc.it);
        if (level->second.empty()) bids_.erase(level);
    } else {
        auto level = asks_.find(loc.price);
        level->second.erase(loc.it);
        if (level->second.empty()) asks_.erase(level);
    }
    index_.erase(found);
    out.push_back(make_modified(id, new_price, new_qty));
    process_limit(loc.side, id, new_price, new_qty, out);
}

std::optional<Price> ReferenceBook::best_bid() const {
    return bids_.empty() ? std::nullopt : std::optional<Price>(bids_.begin()->first);
}

std::optional<Price> ReferenceBook::best_ask() const {
    return asks_.empty() ? std::nullopt : std::optional<Price>(asks_.begin()->first);
}

std::vector<LevelInfo> ReferenceBook::depth(Side side, std::size_t max_levels) const {
    std::vector<LevelInfo> out;
    auto collect = [&](const auto& book) {
        for (const auto& [px, queue] : book) {
            if (out.size() >= max_levels) break;
            Qty total = 0;
            for (const Resting& r : queue) total += r.qty;
            out.push_back(LevelInfo{px, total, static_cast<std::uint32_t>(queue.size())});
        }
    };
    side == Side::Buy ? collect(bids_) : collect(asks_);
    return out;
}

Qty ReferenceBook::resting_qty() const {
    Qty total = 0;
    for (const auto& [px, queue] : bids_)
        for (const Resting& r : queue) total += r.qty;
    for (const auto& [px, queue] : asks_)
        for (const Resting& r : queue) total += r.qty;
    return total;
}

std::string ReferenceBook::check_invariants() const {
    if (!bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first) {
        return "book is crossed";
    }
    std::size_t orders = 0;
    auto check = [&](const auto& book, Side side) -> std::string {
        for (const auto& [px, queue] : book) {
            if (queue.empty()) return "empty price level left in book";
            for (auto it = queue.begin(); it != queue.end(); ++it) {
                if (it->qty == 0) return "resting order with zero quantity";
                const auto idx = index_.find(it->id);
                if (idx == index_.end()) return "resting order missing from id index";
                if (idx->second.side != side || idx->second.price != px || idx->second.it != it) {
                    return "id index disagrees with book";
                }
                ++orders;
            }
        }
        return {};
    };
    if (auto e = check(bids_, Side::Buy); !e.empty()) return e;
    if (auto e = check(asks_, Side::Sell); !e.empty()) return e;
    if (orders != index_.size()) return "id index size mismatch";
    return {};
}

}  // namespace ob
