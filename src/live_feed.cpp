#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <string>
#include <thread>

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include "mde/feeds.hpp"

namespace mde {

namespace {
std::atomic<bool> g_stop{false};
void on_sigint(int) { g_stop = true; }
}  // namespace

// Live feed: Coinbase Advanced Trade WebSocket (public market data, no API key).
// IXWebSocket delivers every message on its own background thread, which is
// therefore the engine's single producer thread.
FeedStats run_live(Engine& engine, const LiveOptions& opt) {
  FeedStats st;
  ix::initNetSystem();
  std::signal(SIGINT, on_sigint);

  Recorder rec;
  if (!opt.record_path.empty() && !rec.open(opt.record_path))
    std::fprintf(stderr, "[live] cannot open %s for recording\n", opt.record_path.c_str());

  std::atomic<std::uint64_t> n{0};
  std::atomic<bool> open{false};

  ix::WebSocket ws;
  ws.setUrl(opt.url);
  ws.disablePerMessageDeflate();
  ws.setPingInterval(20);

  auto subscribe = [&](const char* channel) {
    std::string s = std::string("{\"type\":\"subscribe\",\"product_ids\":[\"") + opt.product +
                    "\"],\"channel\":\"" + channel + "\"}";
    ws.send(s);
  };

  ws.setOnMessageCallback([&](const ix::WebSocketMessagePtr& m) {
    switch (m->type) {
      case ix::WebSocketMessageType::Message: {
        const std::int64_t t = now_ns();  // stamp first, before anything else
        engine.on_message(m->str, t, t);
        if (rec.is_open()) rec.write(t, m->str);
        n.fetch_add(1, std::memory_order_relaxed);
        break;
      }
      case ix::WebSocketMessageType::Open:
        std::printf("[live] connected to %s, subscribing to %s level2 + market_trades\n", opt.url.c_str(),
                    opt.product.c_str());
        subscribe("level2");
        subscribe("market_trades");
        subscribe("heartbeats");
        open = true;
        break;
      case ix::WebSocketMessageType::Close:
        std::printf("[live] connection closed (%d %s)\n", m->closeInfo.code, m->closeInfo.reason.c_str());
        open = false;
        break;
      case ix::WebSocketMessageType::Error:
        std::fprintf(stderr, "[live] error: %s (retries %u)\n", m->errorInfo.reason.c_str(),
                     m->errorInfo.retries);
        break;
      default: break;
    }
  });

  const std::int64_t start = now_ns();
  ws.start();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(opt.seconds);
  while (!g_stop) {
    if (opt.seconds > 0 && std::chrono::steady_clock::now() >= deadline) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  ws.stop();  // joins IXWebSocket's thread: no more on_message() calls after this
  st.wall_ns = now_ns() - start;
  st.messages = n.load();
  if (rec.is_open()) {
    std::printf("[live] recorded %llu messages to %s\n", static_cast<unsigned long long>(rec.count()),
                opt.record_path.c_str());
    rec.close();
  }
  ix::uninitNetSystem();
  return st;
}

}  // namespace mde
