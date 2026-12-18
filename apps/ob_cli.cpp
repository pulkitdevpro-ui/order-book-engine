// Replays a text command file through the order book and prints every event.
//
//   ADD <BUY|SELL> <LIMIT|MARKET|IOC|FOK|POSTONLY> <price> <qty> <id>
//   CANCEL <id>
//   MODIFY <id> <new_price> <new_qty>
//   DEPTH            print the top of the book
//   # comment
//
// Usage: ob_cli <commands.txt>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ob/fast_book.hpp"

using namespace ob;

namespace {

constexpr std::size_t kMaxLineLength = 256;

template <class T>
bool parse_number(const std::string& s, T& out) {
    const char* first = s.data();
    const char* last = first + s.size();
    const auto [ptr, ec] = std::from_chars(first, last, out);
    return ec == std::errc() && ptr == last;
}

void print_depth(const FastBook& book) {
    const auto asks = book.depth(Side::Sell, 5);
    const auto bids = book.depth(Side::Buy, 5);
    std::printf("  ---- book ----\n");
    for (auto it = asks.rbegin(); it != asks.rend(); ++it) {
        std::printf("  ASK %8lld  x %-8llu (%u orders)\n", static_cast<long long>(it->price),
                    static_cast<unsigned long long>(it->qty), it->orders);
    }
    std::printf("  --------------\n");
    for (const auto& l : bids) {
        std::printf("  BID %8lld  x %-8llu (%u orders)\n", static_cast<long long>(l.price),
                    static_cast<unsigned long long>(l.qty), l.orders);
    }
}

bool parse_type(const std::string& s, OrderType& t) {
    if (s == "LIMIT") t = OrderType::Limit;
    else if (s == "MARKET") t = OrderType::Market;
    else if (s == "IOC") t = OrderType::IOC;
    else if (s == "FOK") t = OrderType::FOK;
    else if (s == "POSTONLY") t = OrderType::PostOnly;
    else return false;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: ob_cli <commands.txt>\n");
        return 2;
    }
    std::ifstream in(argv[1]);
    if (!in) {
        std::fprintf(stderr, "error: cannot open '%s'\n", argv[1]);
        return 2;
    }

    FastBook book;
    Events events;
    std::string line;
    std::size_t line_no = 0, bad_lines = 0;
    while (std::getline(in, line)) {
        ++line_no;
        auto bad = [&](const char* why) {
            ++bad_lines;
            std::fprintf(stderr, "line %zu: %s\n", line_no, why);
        };
        if (line.size() > kMaxLineLength) {
            bad("line too long, skipped");
            continue;
        }
        std::istringstream ss(line);
        std::vector<std::string> tok;
        for (std::string t; ss >> t;) tok.push_back(t);
        if (tok.empty() || tok[0][0] == '#') continue;

        events.clear();
        if (tok[0] == "ADD" && tok.size() == 6) {
            NewOrder o;
            if (tok[1] == "BUY") o.side = Side::Buy;
            else if (tok[1] == "SELL") o.side = Side::Sell;
            else { bad("side must be BUY or SELL"); continue; }
            if (!parse_type(tok[2], o.type)) { bad("unknown order type"); continue; }
            if (!parse_number(tok[3], o.price) || !parse_number(tok[4], o.qty) ||
                !parse_number(tok[5], o.id)) {
                bad("price, qty and id must be non-negative integers (price may not be negative here)");
                continue;
            }
            std::printf("> %s\n", line.c_str());
            book.add(o, events);
        } else if (tok[0] == "CANCEL" && tok.size() == 2) {
            OrderId id = 0;
            if (!parse_number(tok[1], id)) { bad("invalid id"); continue; }
            std::printf("> %s\n", line.c_str());
            book.cancel(id, events);
        } else if (tok[0] == "MODIFY" && tok.size() == 4) {
            OrderId id = 0;
            Price px = 0;
            Qty qty = 0;
            if (!parse_number(tok[1], id) || !parse_number(tok[2], px) || !parse_number(tok[3], qty)) {
                bad("invalid number");
                continue;
            }
            std::printf("> %s\n", line.c_str());
            book.modify(id, px, qty, events);
        } else if (tok[0] == "DEPTH" && tok.size() == 1) {
            std::printf("> DEPTH\n");
            print_depth(book);
            continue;
        } else {
            bad("unrecognised command");
            continue;
        }
        for (const auto& e : events) std::printf("  %s\n", to_string(e).c_str());
    }
    std::printf("\nfinal book (%zu resting orders):\n", book.order_count());
    print_depth(book);
    if (bad_lines) std::fprintf(stderr, "%zu malformed line(s) skipped\n", bad_lines);
    return bad_lines ? 1 : 0;
}
