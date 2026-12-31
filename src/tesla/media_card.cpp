#include "tesla/media_card.h"
#include "common/log.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace carplay {

namespace {
constexpr const char* kTag = "mediacard";
// CN-hidden ChromiumAdapter media source with allowUnauthorizedPlayback=true,
// no red heart / favorite button, preserves Audio/EQ settings, zero conflict with NetEase/QQ/Kugou.
constexpr const char* kSource = "XimalayaWeb";

constexpr uint64_t kCoverWaitMs = 800;    // the cover follows the title by 20..520 ms
constexpr uint64_t kSpareCoverMs = 2000;
constexpr uint64_t kRepeatMs = 350;       // after selecting: the source may not have been awake yet
constexpr uint64_t kWakeSettleMs = 150;   // the source takes the card shortly after WakePlayback
constexpr uint64_t kWakeIntervalMs = 5000; // never answer our own echo
constexpr uint64_t kStateRepeatMs = 60;   // lands after chromium-app's stale "loading"/"stopped"
constexpr uint64_t kAutoStopMs = 300;    // the car's own stop follows an item by about 30 ms
constexpr uint64_t kCellSwitchMs = 3000; // ... or comes with the switch to cellular

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

// Extracts string value for `"key" : "value"` tolerating arbitrary whitespace.
std::string json_extract_string(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    const auto skip_space = [&](size_t p) {
        while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
        return p;
    };
    for (size_t pos = json.find(needle); pos != std::string::npos; pos = json.find(needle, pos + needle.size())) {
        size_t p = skip_space(pos + needle.size());
        if (p >= json.size() || json[p] != ':') continue;
        p = skip_space(p + 1);
        if (p >= json.size() || json[p] != '"') continue;
        std::string val;
        for (++p; p < json.size() && json[p] != '"'; ++p) {
            if (json[p] == '\\' && p + 1 < json.size()) ++p;
            val.push_back(json[p]);
        }
        return val;
    }
    return {};
}

std::string message(const char* method, const std::string& params) {
    return std::string("{\"method\":\"") + method + "\",\"params\":{" + params + "}}";
}

std::string field(const char* key, const std::string& value) {
    return std::string("\"") + key + "\":\"" + json_escape(value) + "\"";
}

bool contains(const std::string& text, const std::string& part) {
    return !part.empty() && text.find(part) != std::string::npos;
}

bool due(uint64_t& deadline, uint64_t now) {
    if (deadline == 0 || now < deadline) return false;
    deadline = 0;
    return true;
}
} // namespace

MediaCard::MediaCard(std::string id_prefix, std::string cover_url_base, std::string placeholder_cover)
    : id_prefix_(std::move(id_prefix)), cover_url_base_(std::move(cover_url_base)),
      placeholder_(std::move(placeholder_cover)) {}

void MediaCard::set_enabled(bool enable, uint64_t now) {
    if (enabled_ == enable) return;
    enabled_ = enable;
    LOGI(kTag, "left media card takeover %s", enable ? "ENABLED" : "DISABLED (coexist with car media)");
    if (!enable) {
        if (claimed_) release(true);
    } else if (status_ == 1) {
        claim(now);
    }
}

void MediaCard::claim(uint64_t now) {
    if (!enabled_ || claimed_) return;
    LOGI(kTag, "CarPlay music playing -> claiming %s media card", kSource);
    claimed_ = select_ = true;
    tell_stopped_ = false;
    last_wake_ = 0;
    if (song_.title.empty()) cover_wait_until_ = now + kCoverWaitMs;
}

void MediaCard::release(bool tell_car) {
    claimed_ = select_ = refresh_ = false;
    repeat_at_ = wake_at_ = state_at_ = 0;
    shown_ = {};
    tell_stopped_ = tell_car;
}

// Some players send each lyric line as the title and move the real title into the artist or album.
bool MediaCard::same_song(const Item& next) const {
    if (song_.title.empty()) return false;
    const bool same_artist = next.artist == song_.artist;
    if (next.title == song_.title && (same_artist || song_.artist.empty())) return true;
    if (same_artist && next.album == song_.album) return !next.artist.empty() || !next.album.empty();
    return contains(next.artist, song_.title) || contains(next.album, song_.title) ||
           contains(song_.artist, next.title) || contains(song_.album, next.title);
}

void MediaCard::on_now_playing(const NowPlayingInfo& info, uint64_t now) {
    if (!info.title.empty() || !info.artist.empty()) {
        Item next{info.title, info.artist, info.album, song_.cover};
        if (!same_song(next)) {
            const bool have_cover = spare_cover_at_ && now < spare_cover_at_ + kSpareCoverMs;
            if (!have_cover) next.cover.clear();
            cover_wait_until_ = have_cover ? 0 : now + kCoverWaitMs;
            spare_cover_at_ = 0;
        }
        song_ = std::move(next);
    }
    status_ = info.playback_status;
    if (status_ == 1) claim(now);
}

void MediaCard::on_cover(const std::string& cover, uint64_t now) {
    if (cover == song_.cover) return;
    spare_cover_at_ = song_.cover.empty() ? 0 : now;
    song_.cover = cover;
    cover_wait_until_ = 0;
}

void MediaCard::on_audio_started(uint64_t now) {
    status_ = 1;
    claim(now);
}

void MediaCard::on_session_end() {
    song_ = {};
    status_ = 0;
    cover_wait_until_ = spare_cover_at_ = 0;
    if (claimed_) release(true);
}

void MediaCard::on_car_connected() {
    if (claimed_) refresh_ = true;
}

void MediaCard::set_cell_only(bool cell_only, uint64_t now) {
    if (cell_only && !cell_only_) cell_since_ = now;
    cell_only_ = cell_only;
}

std::optional<HidMediaKey> MediaCard::on_car_message(const std::string& json, uint64_t now) {
    const std::string method = json_extract_string(json, "method");
    if (method.empty() || !enabled_) return std::nullopt;
    const std::string source = json_extract_string(json, "source");
    const std::string state = json_extract_string(json, "state");
    const bool ours = source == kSource;

    if (method == "PlaybackStateReq") {
        // Never answer with the item itself: that makes QtCar ask again, forever.
        if (!shown_.title.empty()) state_at_ = now + kStateRepeatMs;
        return std::nullopt;
    }
    if (method == "WakePlayback" || method == "SleepPlayback" || method == "PlayingSourceChanged" ||
        method == "BrowsingSourceChanged" || method == "SetPlaybackState" ||
        method == "ToggleNext" || method == "TogglePrev") {
        LOGI(kTag, "car: %s source='%s' state='%s' (claimed=%d)", method.c_str(), source.c_str(),
             state.c_str(), claimed_ ? 1 : 0);
    }
    if (!claimed_) return std::nullopt;

    if (method == "SleepPlayback" && ours) { // the user picked another source in the car
        const bool playing = status_ == 1;
        release(false);
        if (playing) return HidMediaKey::Pause;
    } else if (method == "WakePlayback" && (ours || source.empty())) {
        if (last_wake_ == 0 || now >= last_wake_ + kWakeIntervalMs) {
            last_wake_ = now;
            wake_at_ = now + kWakeSettleMs;
        }
    } else if (method == "SeekToTime") {
        seek_back_ = true;
    } else if (method == "ToggleNext" || method == "toggleNext" || method == "SkipForward") {
        return HidMediaKey::NextTrack;
    } else if (method == "TogglePrev" || method == "togglePrev" || method == "SkipBackward") {
        return HidMediaKey::PrevTrack;
    } else if (method == "SetPlaybackState") {
        // On 2026.26.300 the pause button sends 'stop'. QtCar also sends 'stop' by itself while the
        // car is on cellular without a premium plan ("Stopping playback because premium connectivity
        // is required"): right after every item it is sent, and once when it switches to cellular.
        // CarPlay music does not use the car's connection, so those must not pause the phone.
        if (ours && state == "play") return HidMediaKey::Play;
        if (ours && state == "stop" && cell_only_ &&
            (now < item_sent_at_ + kAutoStopMs || now < cell_since_ + kCellSwitchMs)) {
            LOGI(kTag, "ignoring the car's own stop (cellular without premium connectivity)");
            return std::nullopt;
        }
        if (ours && (state == "pause" || state == "stop")) return HidMediaKey::Pause;
        if (!ours && !source.empty() && state == "play") release(false);
    } else if (method == "togglePlay" || method == "TogglePlay") {
        return HidMediaKey::Play;
    } else if (method == "togglePause" || method == "TogglePause") {
        return HidMediaKey::Pause;
    }
    return std::nullopt;
}

std::string MediaCard::state_message() const {
    const char* state = !claimed_ ? "stopped" : status_ == 1 ? "playing" : status_ == 2 ? "paused" : "stopped";
    return message("PlaybackStateResp", field("source", kSource) + "," + field("state", state));
}

std::vector<std::string> MediaCard::poll(uint64_t now) {
    std::vector<std::string> out;
    if (!claimed_) {
        if (tell_stopped_) out.push_back(state_message());
        tell_stopped_ = false;
        return out;
    }
    const std::string no_progress = message("PlaybackTimeDidChange", "\"current\":0,\"duration\":0");
    const bool woken = due(wake_at_, now), repeat = due(repeat_at_, now), state_due = due(state_at_, now);
    if (std::exchange(seek_back_, false)) out.push_back(no_progress);

    // A new song replaces the old one together with its cover, or without one if none comes.
    due(cover_wait_until_, now);
    Item next = shown_;
    if (cover_wait_until_ == 0) {
        next = song_;
        if (next.title.empty()) next.title = "CarPlay";
        if (next.cover.empty()) next.cover = placeholder_;
    }
    if (next.title.empty()) return out;

    const bool selecting = std::exchange(select_, false);
    const bool new_item = std::exchange(refresh_, false) || selecting || woken || next.cover != shown_.cover;
    if (new_item) ++item_no_;
    const std::string id = id_prefix_ + "-" + std::to_string(item_no_);
    if (woken) repeat_at_ = 0;
    if (selecting) {
        out.push_back(message("MediaItemSelected", field("source", kSource) + "," + field("id", id) +
                                                       ",\"containerId\":\"carplay\",\"type\":\"song\""));
        repeat_at_ = now + kRepeatMs;
    }
    const bool full = new_item || repeat;
    if (full || !(next == shown_)) {
        const std::string item = field("source", kSource) + "," + field("id", id) + "," +
                                 field("songName", next.title) + "," + field("artistName", next.artist) + "," +
                                 field("albumName", next.album) +
                                 ",\"isInLibrary\":false,\"isLive\":true,\"contentType\":\"song\"," +
                                 field("artUri", cover_url_base_ + next.cover);
        out.push_back(message("NowPlayingItemWillChange", item));
        out.push_back(message("NowPlayingItemDidChange", item));
        out.push_back(state_message());
        state_at_ = now + kStateRepeatMs;
        item_sent_at_ = now;
    } else if (state_due || status_ != shown_status_) {
        out.push_back(state_message());
    }
    if (full) {
        LOGI(kTag, "card updated%s",
             selecting ? " (claim)" : woken ? " (wake)" : repeat ? " (repeat)" : "");
        out.push_back(no_progress); // no progress bar: CarPlay cannot seek
        out.push_back(message("UpdateAllowedPlayerControls",
                              "\"next\":true,\"previous\":true,\"seek\":false,"
                              "\"shuffle\":false,\"repeat\":false,\"vocals\":false,\"lyrics\":false"));
        out.push_back(message("UpdatePlayerControls",
                              "\"controls\":{\"play_pause\":1,\"prev\":1,\"next\":1,"
                              "\"favorite\":0,\"thumbs_up_np\":0,\"thumbs_down_np\":0,"
                              "\"forward_back_15s\":0,\"start_radio\":0,\"channel_up\":0,\"channel_down\":0}"));
    }
    shown_ = std::move(next);
    shown_status_ = status_;
    return out;
}

uint64_t MediaCard::next_deadline() const {
    if (!claimed_) return 0;
    uint64_t next = 0;
    const auto add = [&](uint64_t t) {
        if (t != 0 && (next == 0 || t < next)) next = t;
    };
    add(repeat_at_);
    add(wake_at_);
    add(state_at_);
    add(cover_wait_until_);
    return next;
}

} // namespace carplay
