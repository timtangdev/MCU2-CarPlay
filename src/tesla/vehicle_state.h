#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace carplay {

// Lightweight read-only monitor of Tesla vehicle gear (Park check) and day/night state.
// Reads factory DataValues via `/usr/local/bin/lv` at a low cadence (~1.5s) and emits
// edge-triggered callbacks only when values change.
class VehicleStateMonitor {
public:
    struct Callbacks {
        std::function<void(bool parked)> on_park_changed;
        std::function<void(bool night)> on_night_changed;
        std::function<void(bool drive_rail_on)> on_drive_rail_changed;
        std::function<void(bool cell_only)> on_cell_only_changed;
    };

    VehicleStateMonitor() = default;
    ~VehicleStateMonitor();

    void set_callbacks(Callbacks cbs);
    void start();
    void stop();

    // Returns -1 if unknown (e.g. non-Tesla host or lv unavailable), 0 = not parked, 1 = parked.
    int parked_state() const { return parked_.load(std::memory_order_acquire); }
    bool is_parked_or_unknown() const { return parked_.load(std::memory_order_acquire) != 0; }
    // Returns -1 if unknown, 0 = day, 1 = night.
    int night_state() const { return night_.load(std::memory_order_acquire); }
    // Returns -1 if unknown, 0 = off, 1 = drive rail powered (vehicle awake / ready to drive).
    int drive_rail_state() const { return drive_rail_on_.load(std::memory_order_acquire); }

    // Reads right now: 1 = online over cellular without a premium plan, 0 = not, -1 = unknown.
    static int query_cell_only();

    // Exposed for unit testing: parse lv raw output strings.
    static int parse_cell_only(const std::string& raw);
    static int parse_park_value(const std::string& raw);
    static int parse_bool_value(const std::string& raw);

private:
    void loop();
    static bool query_lv(const char* key, std::string& out);

    Callbacks cbs_;
    std::atomic<bool> stop_{false};
    std::atomic<int> parked_{-1};
    std::atomic<int> night_{-1};
    std::atomic<int> drive_rail_on_{-1};
    int cell_only_ = -1; // worker thread only
    std::mutex cv_mu_;
    std::condition_variable cv_;
    std::thread worker_;
};

} // namespace carplay
