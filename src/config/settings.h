#pragma once

#include "common/display_layout.h"

#include <string>

namespace carplay {

enum class ConnectionMode {
    WiredOnly,
    PreferWired, // wireless whenever no phone on the cable runs CarPlay
};

// User-visible settings, persisted in <state>/settings.properties.
struct Settings {
    ConnectionMode connection = ConnectionMode::WiredOnly;
    int size_level = kDefaultDisplaySize; // 1 (largest) .. 5 (smallest)
    int fps = 60;          // 60 or 30
    bool hevc = false;     // H.264 default: rock-solid Intel APL VA-API DPB + lower memory
    bool fullscreen = false; // false = right-side card; true = manifest opens the window maximized (reopen app to apply)
    bool bg_render = false;  // keep refreshing offscreen composite window at ~4 FPS while collapsed
    bool reverse_restore = true; // open CarPlay again after reversing if that is what closed it
    bool media_panel = true; // claim left media card & steering controls (false = coexist freely with car media)
    bool english = false;    // UI language: false = 简体中文, true = English

    bool needs_reconnect(const Settings& o) const {
        return size_level != o.size_level || fps != o.fps || hevc != o.hevc;
    }

    bool operator==(const Settings& o) const {
        return connection == o.connection && size_level == o.size_level && fps == o.fps && hevc == o.hevc &&
               fullscreen == o.fullscreen && bg_render == o.bg_render && media_panel == o.media_panel &&
               reverse_restore == o.reverse_restore && english == o.english;
    }
    bool operator!=(const Settings& o) const { return !(*this == o); }
};

// Missing file, unknown keys and out-of-range values all fall back to the defaults.
Settings load_settings(const std::string& path);
bool save_settings(const std::string& path, const Settings& s);

// Replaces `path` in one step so a power cut leaves either the old or the new file.
bool write_file_atomic(const std::string& path, const std::string& content);

} // namespace carplay
