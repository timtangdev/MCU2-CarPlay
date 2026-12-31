#include "tesla/vehicle_state.h"
#include "common/log.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace carplay {

namespace {

constexpr const char* kTag = "veh-state";
constexpr const char* kLvPath = "/usr/local/bin/lv";

std::string strip_quotes_and_space(const std::string& raw) {
    size_t b = 0;
    size_t e = raw.size();
    while (b < e && (std::isspace(static_cast<unsigned char>(raw[b])) || raw[b] == '"')) ++b;
    while (e > b && (std::isspace(static_cast<unsigned char>(raw[e - 1])) || raw[e - 1] == '"')) --e;
    std::string s = raw.substr(b, e - b);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

} // namespace

VehicleStateMonitor::~VehicleStateMonitor() {
    stop();
}

void VehicleStateMonitor::set_callbacks(Callbacks cbs) {
    cbs_ = std::move(cbs);
}

void VehicleStateMonitor::start() {
    if (worker_.joinable()) return;
    struct stat st {};
    if (::stat(kLvPath, &st) != 0) {
        LOGI(kTag, "%s not present; vehicle gear/night monitor inactive", kLvPath);
        return;
    }
    stop_.store(false, std::memory_order_release);
    worker_ = std::thread(&VehicleStateMonitor::loop, this);
}

void VehicleStateMonitor::stop() {
    stop_.store(true, std::memory_order_release);
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

int VehicleStateMonitor::parse_park_value(const std::string& raw) {
    const std::string s = strip_quotes_and_space(raw);
    if (s.empty() || s == "sna" || s == "invalid" || s == "unknown") return -1;
    if (s == "p" || s == "park" || s == "1") return 1;
    if (s == "r" || s == "reverse" || s == "2" ||
        s == "n" || s == "neutral" || s == "3" ||
        s == "d" || s == "drive" || s == "4") {
        return 0;
    }
    return -1;
}

int VehicleStateMonitor::parse_bool_value(const std::string& raw) {
    const std::string s = strip_quotes_and_space(raw);
    if (s == "true" || s == "1" || s == "night" || s == "dark") return 1;
    if (s == "false" || s == "0" || s == "day" || s == "light") return 0;
    return -1;
}

int VehicleStateMonitor::parse_cell_only(const std::string& raw) {
    const std::string s = strip_quotes_and_space(raw);
    if (s.empty() || s == "sna" || s.find("invalid") != std::string::npos) return -1;
    return s == "oncellwithnopremiumconnectivity" ? 1 : 0;
}

int VehicleStateMonitor::query_cell_only() {
    std::string raw;
    return query_lv("GUI_assistantBlockedReason", raw) ? parse_cell_only(raw) : -1;
}

bool VehicleStateMonitor::query_lv(const char* key, std::string& out) {
    int fds[2];
    if (::pipe(fds) != 0) return false;
    ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        return false;
    }
    if (pid == 0) {
        ::close(fds[0]);
        if (::dup2(fds[1], STDOUT_FILENO) < 0) _exit(126);
        int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        ::close(fds[1]);
        ::execl("/usr/bin/timeout", "timeout", "1", kLvPath, key, "1", static_cast<char*>(nullptr));
        ::execl(kLvPath, "lv", key, "1", static_cast<char*>(nullptr));
        _exit(127);
    }

    ::close(fds[1]);
    char buf[128];
    size_t total = 0;
    while (total + 1 < sizeof(buf)) {
        ssize_t n = ::read(fds[0], buf + total, sizeof(buf) - 1 - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        total += static_cast<size_t>(n);
    }
    ::close(fds[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || total == 0) return false;
    buf[total] = '\0';
    out.assign(buf, total);
    return true;
}

void VehicleStateMonitor::loop() {
    LOGI(kTag, "vehicle gear & night-mode monitor started");
    while (!stop_.load(std::memory_order_acquire)) {
        // 1. Shift / Park state
        std::string raw;
        int p = -1;
        if (query_lv("VAPI_shiftState", raw)) {
            p = parse_park_value(raw);
        }
        if (p < 0 && query_lv("VAPI_gear", raw)) {
            p = parse_park_value(raw);
        }
        if (p >= 0) {
            const int prev = parked_.exchange(p, std::memory_order_acq_rel);
            if (prev != p) {
                LOGI(kTag, "park state -> %s", p == 1 ? "PARK" : "NON-PARK");
                if (cbs_.on_park_changed) cbs_.on_park_changed(p == 1);
            }
        }

        // 2. Drive rail (vehicle awake / powered): never ask QtCar to maximize while this is on
        // (2026.26.300 treats "App wants to Maximize while vehicle is parked" as drive-rail power off).
        int rail = -1;
        if (query_lv("VAPI_driveRailOn", raw)) {
            rail = parse_bool_value(raw);
        }
        if (rail >= 0) {
            const int prev = drive_rail_on_.exchange(rail, std::memory_order_acq_rel);
            if (prev != rail) {
                LOGI(kTag, "drive rail -> %s", rail == 1 ? "ON" : "OFF");
                if (cbs_.on_drive_rail_changed) cbs_.on_drive_rail_changed(rail == 1);
            }
        }

        // 3. Day / Night mode
        int n = -1;
        if (query_lv("VAPI_isNighttime", raw)) {
            n = parse_bool_value(raw);
        }
        if (n < 0 && query_lv("LOC_solarAngleDayMode", raw)) {
            int day = parse_bool_value(raw);
            if (day >= 0) n = (day == 0) ? 1 : 0;
        }
        if (n < 0 && query_lv("GUI_displayMode", raw)) {
            n = parse_bool_value(raw);
        }
        if (n >= 0) {
            const int prev = night_.exchange(n, std::memory_order_acq_rel);
            if (prev != n) {
                LOGI(kTag, "night mode -> %s", n == 1 ? "NIGHT" : "DAY");
                if (cbs_.on_night_changed) cbs_.on_night_changed(n == 1);
            }
        }

        // 4. Cellular without a premium plan: QtCar stops streaming sources by itself then
        const int cell_only = query_cell_only();
        if (cell_only >= 0 && cell_only != cell_only_) {
            cell_only_ = cell_only;
            LOGI(kTag, "cellular without premium connectivity -> %s", cell_only == 1 ? "YES" : "NO");
            if (cbs_.on_cell_only_changed) cbs_.on_cell_only_changed(cell_only == 1);
        }

        std::unique_lock<std::mutex> lk(cv_mu_);
        cv_.wait_for(lk, std::chrono::milliseconds(1500), [&] {
            return stop_.load(std::memory_order_acquire);
        });
    }
    LOGI(kTag, "vehicle gear & night-mode monitor stopped");
}

} // namespace carplay
