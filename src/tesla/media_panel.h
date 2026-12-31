#pragma once

#include "common/bytes.h"
#include "tesla/cover_store.h"
#include "tesla/media_card.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace carplay {

// Connects MediaCard to the car: a WebSocket client of ChromiumAdapter (ws://127.0.0.1:9001) and
// the HTTP server QtCar loads the covers from. Decides nothing itself.
class MediaPanelBridge {
public:
    using MediaKeyCb = std::function<void(HidMediaKey)>;

    explicit MediaPanelBridge(uint16_t cover_http_port = 18777, uint16_t adapter_ws_port = 9001);
    ~MediaPanelBridge();

    void set_callback(MediaKeyCb on_key); // before the first phone session
    // Asks right now whether the car is on cellular without a premium plan (-1 = unknown).
    void set_cell_only_query(std::function<int()> query); // before start()
    void set_cell_only(bool cell_only);
    void set_enabled(bool enable);
    void start();
    void stop();

    void update_now_playing(const NowPlayingInfo& info);
    void update_artwork(const Bytes& jpeg);
    void on_media_audio_started();
    void clear();

private:
    void http_loop();
    void serve_cover(int fd);
    void ws_loop();
    int ws_connect(Bytes& early_data);
    void ws_run(int fd, Bytes rx);
    bool ws_receive(int fd, Bytes& rx); // false = the connection is over
    void wake();
    void pause_for(int ms);

    const uint16_t http_port_;
    const uint16_t ws_port_;
    MediaKeyCb on_key_;
    std::function<int()> cell_only_query_;
    CoverStore covers_;

    std::mutex mu_;
    MediaCard card_;

    std::atomic<bool> stop_{false};
    int wake_fd_ = -1;
    std::thread http_thread_;
    std::thread ws_thread_;
};

} // namespace carplay
