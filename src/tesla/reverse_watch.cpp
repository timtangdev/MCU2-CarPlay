#include "tesla/reverse_watch.h"
#include "common/exec.h"
#include "common/log.h"

#include <chrono>

namespace carplay {

namespace {
constexpr const char* kTag = "reverse";

std::string value_of(const std::string& out, const std::string& key) {
    const size_t at = out.find(key + "=");
    if (at == std::string::npos) return "";
    const size_t b = at + key.size() + 1;
    std::string v = out.substr(b, out.find('\n', b) - b);
    if (v.size() >= 2 && v.front() == '"') v = v.substr(1, v.rfind('"') - 1);
    return v[0] == '<' ? "" : v; // "<invalid>"
}

CarView ask_car(std::string& raw) {
    raw = run_output("for v in VAPI_shiftState GUI_backupCameraShowing VAPI_parkBrakeApplied GUI_activeAppView; do "
                     "echo \"$v=$(timeout 1 /usr/local/bin/lv $v 2>/dev/null | head -n 1)\"; done");
    CarView v;
    v.gear = parse_gear(value_of(raw, "VAPI_shiftState"));
    v.camera = value_of(raw, "GUI_backupCameraShowing") == "true";
    v.park_brake = value_of(raw, "VAPI_parkBrakeApplied") == "true";
    v.app = value_of(raw, "GUI_activeAppView");
    return v;
}

// QtCar only takes startApp from an app that is open ("cannot trust request"), or from this name, which
// it treats as the front display itself. After reversing CarPlay is not open.
void open_carplay() {
    const std::string out = run_output(
        "timeout 3 dbus-send --system --print-reply --reply-timeout=2500 --dest=com.tesla.CenterDisplayDbus "
        "/CenterDisplayDbus com.tesla.CenterDisplayDbus.startApp string:SemiDisplay string:CarPlay string:'' 2>&1");
    if (out.find("method return") == std::string::npos) LOGW(kTag, "startApp failed: %s", out.c_str());
    else LOGI(kTag, "startApp sent");
}
} // namespace

void ReverseWatch::start() {
    if (!worker_.joinable()) worker_ = std::thread(&ReverseWatch::run, this);
}

void ReverseWatch::stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void ReverseWatch::set_enabled(bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    enabled_ = on;
    if (!on) logic_.cancel();
}

void ReverseWatch::window_visible(bool visible) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (visible) logic_.shown();
        else if (enabled_) logic_.hidden(now_ms());
    }
    cv_.notify_all();
}

void ReverseWatch::run() {
    std::string logged;
    std::unique_lock<std::mutex> lk(mu_);
    while (!stop_) {
        if (!logic_.watching()) {
            logged.clear();
            cv_.wait(lk, [&] { return stop_ || logic_.watching(); });
            continue;
        }
        lk.unlock();
        std::string raw;
        const CarView v = ask_car(raw);
        for (char& c : raw) if (c == '\n') c = ' ';
        if (raw != logged) LOGI(kTag, "%s", raw.c_str());
        logged = raw;
        lk.lock();
        if (logic_.update(v, now_ms()) == ReverseRestore::Action::Reopen) {
            LOGI(kTag, "camera closed, bringing CarPlay back");
            lk.unlock();
            open_carplay();
            lk.lock();
        }
        cv_.wait_for(lk, std::chrono::milliseconds(500), [&] { return stop_; });
    }
}

} // namespace carplay
