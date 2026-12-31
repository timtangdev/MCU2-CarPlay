#pragma once

#include <cstdint>
#include <mutex>

namespace carplay {

// Gets the music back after a call over the car's own Bluetooth.
//
// The iPhone moves its sound to the car's Bluetooth for the call and leaves it there: it says that
// music plays, but CarPlay gets no music stream, and the car, set to CarPlay, is silent. A new
// CarPlay connection brings the music back. That interrupts the picture for a moment, so it is done
// at most once per call, and only if exactly this is seen. Thread-safe; no clock of its own.
class CallRecovery {
public:
    static constexpr uint64_t kSilentMs = 2000; // playing without a stream for this long

    void on_car_call(bool active) { // the car's hands-free, not a call over CarPlay
        std::lock_guard<std::mutex> lk(mu_);
        if (call_ && !active) armed_ = true;
        if (active) armed_ = false;
        call_ = active;
        since_ = 0;
    }
    void on_playing(bool playing) {
        std::lock_guard<std::mutex> lk(mu_);
        playing_ = playing;
        if (!playing) since_ = 0;
    }
    void on_stream_started(int type, bool media) {
        std::lock_guard<std::mutex> lk(mu_);
        if (type == 100) main_ = true;
        if (type == 102) other_ = true;
        if (media) armed_ = false; // the music is back by itself
        since_ = 0;
    }
    void on_stream_stopped(int type) {
        std::lock_guard<std::mutex> lk(mu_);
        if (type == 100) main_ = false;
        if (type == 102) other_ = false;
        since_ = 0;
    }
    void on_session_end() {
        std::lock_guard<std::mutex> lk(mu_);
        armed_ = playing_ = main_ = other_ = false;
        since_ = 0;
    }

    // True once: reconnect CarPlay now.
    bool due(uint64_t now) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!armed_ || call_ || !playing_ || main_ || other_) {
            since_ = 0;
            return false;
        }
        if (!since_) since_ = now ? now : 1;
        if (now < since_ + kSilentMs) return false;
        armed_ = false;
        since_ = 0;
        return true;
    }

private:
    std::mutex mu_;
    bool call_ = false;
    bool armed_ = false; // a call has ended and no music has come since
    bool playing_ = false;
    bool main_ = false, other_ = false; // streams 100 and 102
    uint64_t since_ = 0;
};

} // namespace carplay
