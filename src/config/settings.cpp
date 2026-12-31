#include "config/settings.h"
#include "common/display_layout.h"
#include "common/log.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <unistd.h>

namespace carplay {

namespace {
constexpr const char* kTag = "settings";
} // namespace

bool write_file_atomic(const std::string& path, const std::string& content) {
    const std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        LOGE(kTag, "open %s failed: %s", tmp.c_str(), std::strerror(errno));
        return false;
    }
    size_t off = 0;
    bool ok = true;
    while (off < content.size()) {
        ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        off += static_cast<size_t>(n);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (ok && ::rename(tmp.c_str(), path.c_str()) != 0) ok = false;
    if (!ok) {
        LOGE(kTag, "write %s failed: %s", path.c_str(), std::strerror(errno));
        ::unlink(tmp.c_str());
    }
    return ok;
}

Settings load_settings(const std::string& path) {
    Settings s;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        // Not "display_size": files from before the levels were redefined use that key, and the same
        // number means another size now, so those start over at the default.
        if (key == "display_level") {
            int v = std::atoi(val.c_str());
            if (v >= 1 && v <= kDisplaySizeLevels) s.size_level = v;
        } else if (key == "fps") {
            int v = std::atoi(val.c_str());
            if (v == 30 || v == 60) s.fps = v;
        } else if (key == "codec") {
            s.hevc = (val == "h265");
        } else if (key == "fullscreen") {
            if (val == "on" || val == "1" || val == "true") s.fullscreen = true;
            else if (val == "off" || val == "0" || val == "false") s.fullscreen = false;
        } else if (key == "connection") {
            if (val == "auto") s.connection = ConnectionMode::PreferWired;
            else if (val == "wired") s.connection = ConnectionMode::WiredOnly;
        } else if (key == "bg_render") {
            if (val == "on" || val == "1" || val == "true") s.bg_render = true;
            else if (val == "off" || val == "0" || val == "false") s.bg_render = false;
        } else if (key == "reverse_restore") {
            s.reverse_restore = (val != "off");
        } else if (key == "media_panel") {
            if (val == "on" || val == "1" || val == "true") s.media_panel = true;
            else if (val == "off" || val == "0" || val == "false") s.media_panel = false;
        } else if (key == "language") {
            if (val == "en" || val == "english") s.english = true;
            else if (val == "zh" || val == "zh-cn" || val == "chinese") s.english = false;
        }
    }
    return s;
}

bool save_settings(const std::string& path, const Settings& s) {
    std::string out;
    out += std::string("connection=") + (s.connection == ConnectionMode::PreferWired ? "auto" : "wired") + "\n";
    out += "display_level=" + std::to_string(s.size_level) + "\n";
    out += "fps=" + std::to_string(s.fps) + "\n";
    out += std::string("codec=") + (s.hevc ? "h265" : "h264") + "\n";
    out += std::string("fullscreen=") + (s.fullscreen ? "on" : "off") + "\n";
    out += std::string("bg_render=") + (s.bg_render ? "on" : "off") + "\n";
    out += std::string("reverse_restore=") + (s.reverse_restore ? "on" : "off") + "\n";
    out += std::string("media_panel=") + (s.media_panel ? "on" : "off") + "\n";
    out += std::string("language=") + (s.english ? "en" : "zh") + "\n";
    return write_file_atomic(path, out);
}

} // namespace carplay
