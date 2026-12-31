#pragma once

#include <cctype>
#include <cstdint>
#include <string>

namespace carplay {

enum class Gear { Unknown, Park, Reverse, Neutral, Drive };

// What the car says about itself, as far as it matters here.
struct CarView {
    Gear gear = Gear::Unknown;
    bool camera = false;      // the reversing picture is on screen
    bool park_brake = false;  // stands in for P when the gear cannot be read
    std::string app;          // QtCar's name of the app that is open, "" = none
};

// "R", "Reverse", "DI_GEAR_R" or QtCar's number.
inline Gear parse_gear(const std::string& text) {
    std::string t;
    for (const char c : text) if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') t += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    const size_t us = t.rfind('_');
    if (us != std::string::npos) t.erase(0, us + 1);
    if (t == "P" || t == "PARK" || t == "1") return Gear::Park;
    if (t == "R" || t == "REVERSE" || t == "2") return Gear::Reverse;
    if (t == "N" || t == "NEUTRAL" || t == "3") return Gear::Neutral;
    if (t == "D" || t == "DRIVE" || t == "4") return Gear::Drive;
    return Gear::Unknown;
}

// QtCar closes every app but the camera when the car goes into reverse, and leaves it at that. This
// decides whether and when CarPlay comes back: only if reverse is what took it away, once the camera
// picture is gone, and only in Drive: 2026.26.300 can power the drive rail off when an app asks for the
// screen while parked, so a gear that cannot be read means no.
// Nothing has to be read from the car unless watching() says so.
class ReverseRestore {
public:
    enum class Action { None, Reopen };

    bool watching() const { return state_ != State::Idle; }

    void hidden(uint64_t now) {
        if (state_ != State::Idle) return;
        state_ = State::Asking;
        since_ = now;
    }
    void shown() { state_ = State::Idle; } // by us or by the user
    void cancel() { state_ = State::Idle; }

    Action update(const CarView& v, uint64_t now) {
        const bool reversing = v.gear == Gear::Reverse || v.camera || is_camera(v.app);
        const bool parked = v.gear == Gear::Park || (v.gear == Gear::Unknown && v.park_brake);
        switch (state_) {
            case State::Idle: break;
            case State::Asking: // was it reverse, or did the user put the card away?
                if (reversing) {
                    state_ = State::Reversing;
                    since_ = busy_ = now;
                } else if (now - since_ >= kAskMs) {
                    state_ = State::Idle;
                }
                break;
            case State::Reversing:
                if (now - since_ >= kGiveUpMs) state_ = State::Idle;
                else if (reversing) busy_ = now;
                else if (parked || !(v.app.empty() || is_ours(v.app))) state_ = State::Idle; // arrived, or using something else
                else if (v.gear == Gear::Drive && now - busy_ >= kClearMs) {
                    state_ = State::Reopening;
                    since_ = now;
                    again_ = true;
                    return Action::Reopen;
                }
                break;
            case State::Reopening: // until shown()
                if (reversing) {
                    state_ = State::Reversing;
                    since_ = busy_ = now;
                } else if (now - since_ >= kReopenMs) {
                    if (!again_ || v.gear != Gear::Drive || !(v.app.empty() || is_ours(v.app))) {
                        state_ = State::Idle;
                        break;
                    }
                    again_ = false;
                    since_ = now;
                    return Action::Reopen;
                }
                break;
        }
        return Action::None;
    }

    static constexpr uint64_t kAskMs = 4000;
    static constexpr uint64_t kClearMs = 800; // R-D-R while turning round
    static constexpr uint64_t kReopenMs = 5000;
    static constexpr uint64_t kGiveUpMs = 10 * 60 * 1000;

private:
    enum class State { Idle, Asking, Reversing, Reopening };

    static bool is_camera(std::string app) {
        for (char& c : app) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return app.find("camera") != std::string::npos;
    }
    static bool is_ours(const std::string& app) { return app.rfind("CarPlay", 0) == 0; }

    State state_ = State::Idle;
    uint64_t since_ = 0;
    uint64_t busy_ = 0; // last time the car was reversing
    bool again_ = false;
};

} // namespace carplay
