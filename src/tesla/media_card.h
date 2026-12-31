#pragma once

#include "airplay/hid.h"
#include "apple/iap2_session.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace carplay {

// What the car's left media card should show, and the ChromiumAdapter messages that get it there.
// No threads, sockets or clock of its own: feed it events, then send what poll() returns.
//
// The card is only claimed while the phone plays music, so the car's own player and CarPlay
// navigation coexist; once the car switches to another source the claim is given up.
class MediaCard {
public:
    // Item ids start with `id_prefix`, which must differ between runs of the program: QtCar does
    // not load the cover of an item whose id it is already showing.
    MediaCard(std::string id_prefix, std::string cover_url_base, std::string placeholder_cover);

    void set_enabled(bool enable, uint64_t now);
    bool enabled() const { return enabled_; }

    // The phone
    void on_now_playing(const NowPlayingInfo& info, uint64_t now);
    void on_cover(const std::string& cover, uint64_t now);
    void on_audio_started(uint64_t now);
    void on_session_end();

    // The car
    void on_car_connected(); // nothing sent earlier can be relied on
    // The car is online over cellular without a premium plan: QtCar then stops the borrowed source
    // by itself, see on_car_message().
    void set_cell_only(bool cell_only, uint64_t now);
    std::optional<HidMediaKey> on_car_message(const std::string& json, uint64_t now);

    std::vector<std::string> poll(uint64_t now);
    uint64_t next_deadline() const; // when to poll again without a new event; 0 = never

private:
    struct Item {
        std::string title;
        std::string artist;
        std::string album;
        std::string cover;
        bool operator==(const Item& o) const {
            return title == o.title && artist == o.artist && album == o.album && cover == o.cover;
        }
    };

    void claim(uint64_t now);
    void release(bool tell_car);
    bool same_song(const Item& next) const;
    std::string state_message() const;

    const std::string id_prefix_;
    const std::string cover_url_base_;
    const std::string placeholder_;

    // The phone's side
    Item song_; // empty cover = not received yet
    int status_ = 0; // 0 stopped, 1 playing, 2 paused
    uint64_t cover_wait_until_ = 0; // the song is held back for its cover; 0 = ready
    uint64_t spare_cover_at_ = 0; // a second cover came for this song: it may be the next song's

    // The card
    bool enabled_ = true;
    bool claimed_ = false;
    bool select_ = false;
    bool refresh_ = false;
    bool tell_stopped_ = false;
    bool seek_back_ = false;
    Item shown_; // empty title = nothing yet
    int shown_status_ = 0;
    uint64_t item_no_ = 0;
    uint64_t repeat_at_ = 0;
    uint64_t wake_at_ = 0;
    uint64_t last_wake_ = 0;
    uint64_t state_at_ = 0;
    uint64_t item_sent_at_ = 0; // when the car was last sent an item
    bool cell_only_ = false;
    uint64_t cell_since_ = 0;
};

} // namespace carplay
