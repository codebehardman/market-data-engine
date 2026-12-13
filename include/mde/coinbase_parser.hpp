#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <simdjson.h>

#include "mde/types.hpp"

namespace mde {

// Parses Coinbase Advanced Trade WebSocket messages (wss://advanced-trade-ws.coinbase.com)
// for the "level2" (channel "l2_data") and "market_trades" channels into
// normalised MdEvents. Uses simdjson's On-Demand API so only the fields we
// read are materialised.
class CoinbaseParser {
 public:
  enum class Result { Events, Ignored, Error };

  CoinbaseParser();

  // Parses one wire message. Appends events to `out` (which is NOT cleared).
  // The last appended event gets end_of_msg = true.
  Result parse(std::string_view msg, std::int64_t t_recv, std::vector<MdEvent>& out);

  std::uint64_t sequence_gaps() const { return seq_gaps_; }
  // Coinbase restarts sequence_num at 0 on every new connection. A 0 after the
  // first message is counted here (a reconnect), not as a gap. Because it is
  // detected from the data, replaying a capture reports the same count.
  std::uint64_t reconnects() const { return reconnects_; }
  std::uint64_t errors() const { return errors_; }
  const std::string& last_error() const { return last_error_; }

 private:
  simdjson::ondemand::parser parser_;
  std::string buf_;  // reusable padded copy of the message
  std::int64_t last_seq_ = -1;
  std::uint64_t seq_gaps_ = 0;
  std::uint64_t reconnects_ = 0;
  std::uint64_t errors_ = 0;
  std::string last_error_;
};

}  // namespace mde
