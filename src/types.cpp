#include "ob/types.hpp"

namespace ob {

RejectReason validate(const NewOrder& o, const BookConfig& cfg) {
    if (o.id == 0) return RejectReason::InvalidId;
    if (o.qty == 0 || o.qty > cfg.max_qty) return RejectReason::InvalidQty;
    if (o.type != OrderType::Market && (o.price < cfg.min_price || o.price > cfg.max_price)) {
        return RejectReason::InvalidPrice;
    }
    return RejectReason::None;
}

const char* to_string(Side s) { return s == Side::Buy ? "BUY" : "SELL"; }

const char* to_string(OrderType t) {
    switch (t) {
        case OrderType::Limit: return "LIMIT";
        case OrderType::Market: return "MARKET";
        case OrderType::IOC: return "IOC";
        case OrderType::FOK: return "FOK";
        case OrderType::PostOnly: return "POSTONLY";
    }
    return "?";
}

const char* to_string(RejectReason r) {
    switch (r) {
        case RejectReason::None: return "none";
        case RejectReason::InvalidId: return "invalid id";
        case RejectReason::DuplicateId: return "duplicate id";
        case RejectReason::InvalidQty: return "invalid quantity";
        case RejectReason::InvalidPrice: return "invalid price";
        case RejectReason::UnknownOrder: return "unknown order";
        case RejectReason::WouldCross: return "would cross the book";
        case RejectReason::FokUnfillable: return "cannot be filled completely";
        case RejectReason::BookFull: return "book is full";
    }
    return "?";
}

std::string to_string(const Event& e) {
    switch (e.type) {
        case EventType::Accepted:
            return "ACCEPTED  id=" + std::to_string(e.id) + " px=" + std::to_string(e.price) +
                   " qty=" + std::to_string(e.qty);
        case EventType::Rejected:
            return "REJECTED  id=" + std::to_string(e.id) + " reason=" + to_string(e.reason);
        case EventType::Trade:
            return "TRADE     taker=" + std::to_string(e.id) + " maker=" + std::to_string(e.maker) +
                   " px=" + std::to_string(e.price) + " qty=" + std::to_string(e.qty);
        case EventType::Cancelled:
            return "CANCELLED id=" + std::to_string(e.id) + " qty=" + std::to_string(e.qty);
        case EventType::Modified:
            return "MODIFIED  id=" + std::to_string(e.id) + " px=" + std::to_string(e.price) +
                   " qty=" + std::to_string(e.qty);
    }
    return "?";
}

}  // namespace ob
