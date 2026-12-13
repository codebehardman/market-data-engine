#include "mde/coinbase_parser.hpp"

#include <cstring>

namespace mde {

bool parse_decimal(std::string_view s, std::int64_t& out) {
  if (s.empty()) return false;
  std::size_t i = 0;
  bool neg = false;
  if (s[0] == '-') {
    neg = true;
    i = 1;
  }
  std::int64_t ip = 0;
  bool any = false;
  for (; i < s.size() && s[i] != '.'; ++i) {
    const char c = s[i];
    if (c < '0' || c > '9') return false;
    ip = ip * 10 + (c - '0');
    any = true;
  }
  std::int64_t frac = 0;
  int digits = 0;
  if (i < s.size() && s[i] == '.') {
    ++i;
    for (; i < s.size(); ++i) {
      const char c = s[i];
      if (c < '0' || c > '9') return false;
      if (digits < 8) {
        frac = frac * 10 + (c - '0');
        ++digits;
      }
      any = true;
    }
  }
  if (!any) return false;
  for (; digits < 8; ++digits) frac *= 10;
  const std::int64_t v = ip * kScale + frac;
  out = neg ? -v : v;
  return true;
}

CoinbaseParser::CoinbaseParser() { buf_.reserve(1 << 20); }

namespace {
inline std::string_view sv(simdjson::ondemand::value v) {
  std::string_view s;
  if (v.get_string().get(s)) return {};
  return s;
}
}  // namespace

CoinbaseParser::Result CoinbaseParser::parse(std::string_view msg, std::int64_t t_recv,
                                             std::vector<MdEvent>& out) {
  using namespace simdjson;
  // simdjson needs SIMDJSON_PADDING readable bytes past the end of the input.
  buf_.assign(msg.data(), msg.size());
  if (buf_.capacity() < msg.size() + SIMDJSON_PADDING) buf_.reserve(msg.size() + SIMDJSON_PADDING);

  const std::size_t first = out.size();
  ondemand::document doc;
  if (parser_.iterate(buf_.data(), buf_.size(), buf_.capacity()).get(doc)) {
    ++errors_;
    last_error_ = "json iterate failed";
    return Result::Error;
  }

  std::string_view channel;
  std::int64_t seq = -1;
  // Coinbase numbers sequence_num per connection across all channels (heartbeats and
  // subscriptions included), so non-data messages still have to advance last_seq_.
  bool skip = false;
  // Fields are read in document order: channel, client_id, timestamp, sequence_num, events.
  ondemand::object root;
  if (doc.get_object().get(root)) {
    ++errors_;
    last_error_ = "root is not an object";
    return Result::Error;
  }

  for (auto field : root) {
    std::string_view key;
    if (field.unescaped_key().get(key)) break;
    if (key == "channel") {
      channel = sv(field.value());  // points into buf_, valid for this call
      skip = channel != "l2_data" && channel != "market_trades";
    } else if (key == "sequence_num") {
      std::int64_t s;
      if (!field.value().get_int64().get(s)) seq = s;
      if (skip) break;  // sequence number is all we need from a non-data message
    } else if (key == "type") {
      // {"type":"error","message":...}
      std::string_view t = sv(field.value());
      if (t == "error") {
        ++errors_;
        last_error_ = "exchange error message";
        return Result::Error;
      }
    } else if (key == "events") {
      if (skip) break;
      const bool is_l2 = channel == "l2_data";
      ondemand::array events;
      if (field.value().get_array().get(events)) break;
      for (auto ev_v : events) {
        ondemand::object ev;
        if (ev_v.get_object().get(ev)) continue;
        bool snapshot = false;
        for (auto ef : ev) {
          std::string_view ek;
          if (ef.unescaped_key().get(ek)) break;
          if (ek == "type") {
            snapshot = sv(ef.value()) == "snapshot";
            if (snapshot && is_l2) {
              MdEvent e{};
              e.type = EventType::SnapshotBegin;
              e.t_recv = t_recv;
              out.push_back(e);
            }
          } else if (is_l2 && ek == "updates") {
            ondemand::array ups;
            if (ef.value().get_array().get(ups)) break;
            for (auto u_v : ups) {
              ondemand::object u;
              if (u_v.get_object().get(u)) continue;
              MdEvent e{};
              e.type = EventType::Level;
              e.t_recv = t_recv;
              bool ok_px = false, ok_q = false;
              for (auto uf : u) {
                std::string_view uk;
                if (uf.unescaped_key().get(uk)) break;
                if (uk == "side") {
                  const std::string_view s = sv(uf.value());
                  e.side = (s == "bid") ? Side::Bid : Side::Ask;  // "offer"/"ask" -> Ask
                } else if (uk == "price_level") {
                  ok_px = parse_decimal(sv(uf.value()), e.price);
                } else if (uk == "new_quantity") {
                  ok_q = parse_decimal(sv(uf.value()), e.qty);
                }
              }
              if (ok_px && ok_q) out.push_back(e);
            }
          } else if (!is_l2 && ek == "trades") {
            ondemand::array trs;
            if (ef.value().get_array().get(trs)) break;
            for (auto t_v : trs) {
              ondemand::object t;
              if (t_v.get_object().get(t)) continue;
              MdEvent e{};
              e.type = EventType::Trade;
              e.t_recv = t_recv;
              bool ok_px = false, ok_q = false;
              for (auto tf : t) {
                std::string_view tk;
                if (tf.unescaped_key().get(tk)) break;
                if (tk == "price") ok_px = parse_decimal(sv(tf.value()), e.price);
                else if (tk == "size") ok_q = parse_decimal(sv(tf.value()), e.qty);
                else if (tk == "side") e.side = sv(tf.value()) == "BUY" ? Side::Bid : Side::Ask;
              }
              // Skip the initial trades snapshot (historical prints, not live flow).
              if (ok_px && ok_q && !snapshot) out.push_back(e);
            }
          }
        }
      }
    }
  }

  if (seq >= 0) {
    if (last_seq_ >= 0 && seq == 0) ++reconnects_;  // new connection, numbering restarts
    else if (last_seq_ >= 0 && seq != last_seq_ + 1) ++seq_gaps_;
    last_seq_ = seq;
  }
  if (skip || out.size() == first) return Result::Ignored;

  const std::int64_t t_parsed = now_ns();
  for (std::size_t i = first; i < out.size(); ++i) {
    out[i].t_parsed = t_parsed;
    out[i].seq = static_cast<std::uint64_t>(seq < 0 ? 0 : seq);
  }
  out.back().end_of_msg = true;
  return Result::Events;
}

}  // namespace mde
