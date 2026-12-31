// The left media card: covers, card state machine, and both sockets against a fake car.
#include "common/log.h"
#include "tesla/cover_store.h"
#include "tesla/media_card.h"
#include "tesla/media_panel.h"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        std::exit(1); \
    } \
} while (0)

using namespace carplay;
using Messages = std::vector<std::string>;

namespace {

int count(const Messages& msgs, const std::string& what) {
    int n = 0;
    for (const auto& m : msgs) n += m.find(what) != std::string::npos;
    return n;
}

std::string value(const Messages& msgs, const std::string& method, const std::string& key) {
    for (const auto& m : msgs) {
        if (m.find("\"" + method + "\"") == std::string::npos) continue;
        const std::string k = "\"" + key + "\":\"";
        const size_t at = m.find(k);
        if (at != std::string::npos) return m.substr(at + k.size(), m.find('"', at + k.size()) - at - k.size());
    }
    return "";
}

NowPlayingInfo song(const char* title, const char* artist, const char* album, int status = 1) {
    NowPlayingInfo np;
    np.title = title;
    np.artist = artist;
    np.album = album;
    np.playback_status = static_cast<uint8_t>(status);
    return np;
}

void test_cover_store() {
    const Bytes a(100, 1), b(100, 2), none = {9};
    CoverStore first(none), restarted(none);
    CHECK(first.put(a) != first.put(b));
    CHECK(first.put(a) == restarted.put(a)); // same picture, same URL, in every run
    CHECK(*first.get(first.put(b)) == b && *first.get(first.placeholder()) == none);
    CHECK(!first.get("1.jpg") && !first.get(""));
    for (uint8_t i = 10; i < 17; ++i) first.put(Bytes(10, i));
    CHECK(first.get(restarted.put(b)) && !first.get(restarted.put(a))); // the oldest goes first
    CHECK(first.get(first.placeholder()));
    std::printf("[PASS] test_cover_store\n");
}

struct Card {
    uint64_t t = 1000;
    MediaCard card;
    explicit Card(const char* run = "run1") : card(run, "http://c/", "none.jpg") {}
    Messages at(uint64_t ms) { t += ms; return card.poll(t); }
    void play(const NowPlayingInfo& np) { card.on_now_playing(np, t); }
    void cover(const char* name) { card.on_cover(name, t); }
    std::optional<HidMediaKey> car(const char* method, const char* rest = "") {
        return card.on_car_message(std::string("{ \"method\" : \"") + method + "\", \"params\" : {" + rest + "}}", t);
    }
};
const char* kOurs = "\"source\" : \"XimalayaWeb\"";

void test_card_songs_and_lyrics() {
    Card x;
    // As recorded: an empty update first, then the title, then the cover.
    x.play(song("", "", ""));
    x.play(song("Old", "Someone", "Before"));
    CHECK(x.at(0).empty());
    CHECK(x.card.next_deadline() == x.t + 800);
    x.at(32);
    x.cover("old.jpg");
    auto m = x.at(0);
    CHECK(count(m, "MediaItemSelected") == 1 && value(m, "NowPlayingItemDidChange", "songName") == "Old");
    CHECK(value(m, "NowPlayingItemDidChange", "artUri") == "http://c/old.jpg");
    CHECK(value(m, "MediaItemSelected", "id") == value(m, "NowPlayingItemDidChange", "id"));
    std::string id = value(m, "NowPlayingItemDidChange", "id");
    m = x.at(60);
    CHECK(m.size() == 1 && value(m, "PlaybackStateResp", "state") == "playing");
    m = x.at(290);
    CHECK(value(m, "NowPlayingItemDidChange", "id") == id && count(m, "MediaItemSelected") == 0);
    x.at(60);
    CHECK(x.at(5000).empty() && x.card.next_deadline() == 0);

    // Next song: title and cover change together.
    x.play(song("Teenage Dream", "Katy Perry", "Teenage Dream"));
    CHECK(x.at(0).empty() && x.at(200).empty());
    x.play(song("Teenage Dream", "Katy Perry", "Teenage Dream", 2));
    m = x.at(0);
    CHECK(m.size() == 1 && value(m, "PlaybackStateResp", "state") == "paused");
    x.play(song("Teenage Dream", "Katy Perry", "Teenage Dream"));
    x.cover("dream.jpg");
    m = x.at(60);
    CHECK(value(m, "NowPlayingItemDidChange", "songName") == "Teenage Dream");
    CHECK(value(m, "NowPlayingItemDidChange", "artUri") == "http://c/dream.jpg");
    CHECK(value(m, "NowPlayingItemDidChange", "id") != id);
    id = value(m, "NowPlayingItemDidChange", "id");
    x.at(60);

    // Lyric lines as titles: at once, same item, same cover, no controls.
    for (const char* line : {"You think I'm pretty", "Without any makeup on"}) {
        x.play(song(line, "Teenage Dream", "Katy Perry"));
        m = x.at(0);
        CHECK(m.size() == 3 && value(m, "NowPlayingItemDidChange", "songName") == line);
        CHECK(value(m, "NowPlayingItemDidChange", "id") == id);
        CHECK(value(m, "NowPlayingItemDidChange", "artUri") == "http://c/dream.jpg");
        x.at(60);
    }
    x.play(song("Without any makeup on", "Teenage Dream", "Katy Perry"));
    CHECK(x.at(0).empty()); // nothing new
    x.play(song("Teenage Dream", "Katy Perry", "Teenage Dream")); // lyrics switched off
    CHECK(value(x.at(0), "NowPlayingItemDidChange", "artUri") == "http://c/dream.jpg");
    x.at(60);

    // A song without a cover does not keep the previous one.
    x.play(song("Bare", "Nobody", "Nothing"));
    CHECK(x.at(799).empty());
    m = x.at(1);
    CHECK(value(m, "NowPlayingItemDidChange", "songName") == "Bare");
    CHECK(value(m, "NowPlayingItemDidChange", "artUri") == "http://c/none.jpg");
    x.at(60);
    x.cover("late.jpg");
    CHECK(value(x.at(0), "NowPlayingItemDidChange", "artUri") == "http://c/late.jpg");
    x.at(60);

    // The cover may also come first.
    x.cover("next.jpg");
    x.at(10);
    x.play(song("Next", "Other", "Else"));
    m = x.at(0);
    CHECK(value(m, "NowPlayingItemDidChange", "songName") == "Next");
    CHECK(value(m, "NowPlayingItemDidChange", "artUri") == "http://c/next.jpg");

    // The same cover again says nothing about the next song.
    x.at(60);
    x.cover("next.jpg");
    x.play(song("Bare", "Nobody", "Nothing"));
    CHECK(x.at(0).empty());
    CHECK(value(x.at(800), "NowPlayingItemDidChange", "artUri") == "http://c/none.jpg");
    x.at(60);

    // Recordings without artist and album: another title is another song, a repeated one is not.
    x.play(song("Memo 1", "", ""));
    x.cover("memo.jpg");
    CHECK(value(x.at(0), "NowPlayingItemDidChange", "artUri") == "http://c/memo.jpg");
    x.at(60);
    x.play(song("Memo 1", "", "", 2));
    m = x.at(0);
    CHECK(m.size() == 1 && value(m, "PlaybackStateResp", "state") == "paused");
    CHECK(x.at(1000).empty());
    x.play(song("Memo 1", "Me", "Memos")); // the rest of its details
    CHECK(value(x.at(0), "NowPlayingItemDidChange", "artUri") == "http://c/memo.jpg");
    x.play(song("Memo 2", "", ""));
    x.play(song("Memo 3", "", ""));
    CHECK(count(x.at(799), "NowPlaying") == 0);
    CHECK(value(x.at(1), "NowPlayingItemDidChange", "artUri") == "http://c/none.jpg");

    Card restarted("run2");
    restarted.play(song("Old", "Someone", "Before"));
    restarted.cover("old.jpg");
    CHECK(value(restarted.at(0), "NowPlayingItemDidChange", "id").rfind("run2-", 0) == 0);
    std::printf("[PASS] test_card_songs_and_lyrics\n");
}

void test_card_and_car() {
    Card x;
    x.play(song("A", "B", "C", 2));
    x.cover("a.jpg");
    CHECK(x.at(0).empty() && !x.car("ToggleNext")); // paused: the car keeps its own card
    x.card.on_audio_started(x.t);
    auto m = x.at(0);
    CHECK(count(m, "MediaItemSelected") == 1);
    const std::string id = value(m, "NowPlayingItemDidChange", "id");
    x.at(60);

    {
        Card early; // woken before the repeat: one more round, not two
        early.play(song("A", "B", "C"));
        early.cover("a.jpg");
        early.at(0);
        early.at(60);
        early.car("WakePlayback", kOurs);
        CHECK(count(early.at(150), "DidChange\",\"params\":{\"source\"") == 1);
        early.at(60);
        CHECK(early.card.next_deadline() == 0);
    }

    // The source wakes up late: present everything again as a new item, once.
    x.t += 800;
    x.at(0);
    x.car("WakePlayback", kOurs);
    CHECK(value(x.at(149), "NowPlayingItemDidChange", "id").empty());
    m = x.at(1);
    CHECK(!value(m, "NowPlayingItemDidChange", "id").empty() && value(m, "NowPlayingItemDidChange", "id") != id);
    x.car("WakePlayback", kOurs);
    x.at(200);
    CHECK(x.at(200).empty() && x.card.next_deadline() == 0);

    x.car("PlaybackStateReq");
    CHECK(x.at(59).empty());
    CHECK(value(x.at(1), "PlaybackStateResp", "state") == "playing");
    x.car("SeekToTime");
    CHECK(count(x.at(0), "PlaybackTimeDidChange") == 1);
    CHECK(x.car("ToggleNext") == HidMediaKey::NextTrack && x.car("TogglePrev") == HidMediaKey::PrevTrack);
    CHECK(x.car("SetPlaybackState", "\"source\":\"XimalayaWeb\",\"state\":\"pause\"") == HidMediaKey::Pause);
    CHECK(x.car("SetPlaybackState", "\"source\":\"XimalayaWeb\",\"state\":\"play\"") == HidMediaKey::Play);

    // Pause and play in quick succession: the phone reports no change, the car still needs an answer.
    x.at(2000);
    x.car("SetPlaybackState", "\"source\":\"XimalayaWeb\",\"state\":\"stop\"");
    x.t += 1000;
    CHECK(x.car("SetPlaybackState", "\"source\":\"XimalayaWeb\",\"state\":\"play\"") == HidMediaKey::Play);
    CHECK(x.at(699).empty() && x.card.next_deadline() == x.t + 1);
    m = x.at(1);
    CHECK(m.size() == 1 && value(m, "PlaybackStateResp", "state") == "playing");

    // The pause button sends "stop", and so does QtCar by itself on cellular without premium.
    {
        const char* stop = "\"source\":\"XimalayaWeb\",\"state\":\"stop\"";
        Card c;
        c.play(song("A", "B", "C"));
        c.cover("a.jpg");
        CHECK(!c.at(0).empty());
        c.t += 30;
        CHECK(c.car("SetPlaybackState", stop) == HidMediaKey::Pause); // on Wi-Fi it is always the user
        c.card.set_cell_only(true);
        for (int ms : {0, 37, 1100, 5000}) { // after an item, or for a refused steering-wheel next
            c.t += static_cast<uint64_t>(ms);
            CHECK(!c.car("SetPlaybackState", stop));
        }
        CHECK(c.car("ToggleNext") == HidMediaKey::NextTrack);
        c.card.set_cell_only(false);
        CHECK(c.car("SetPlaybackState", stop) == HidMediaKey::Pause);
    }

    // The adapter restarts: everything again, without taking the source again.
    x.card.on_car_connected();
    m = x.at(0);
    CHECK(count(m, "NowPlayingItemDidChange") == 1 && count(m, "MediaItemSelected") == 0);

    // The user picks another source in the car, then plays on the phone again.
    CHECK(x.car("SleepPlayback", kOurs) == HidMediaKey::Pause);
    CHECK(x.at(1000).empty() && !x.car("ToggleNext"));
    x.play(song("A", "B", "C", 2));
    CHECK(x.at(0).empty());
    x.play(song("A", "B", "C"));
    m = x.at(0);
    CHECK(count(m, "MediaItemSelected") == 1 && value(m, "NowPlayingItemDidChange", "artUri") == "http://c/a.jpg");
    CHECK(!x.car("SetPlaybackState", "\"source\":\"NetEaseMusicWeb\",\"state\":\"play\""));
    CHECK(x.at(1000).empty());

    // The phone goes away while the car is unreachable: told once it is back.
    x.play(song("A", "B", "C"));
    x.at(0);
    x.card.on_session_end();
    x.card.on_car_connected();
    m = x.at(0);
    CHECK(m.size() == 1 && value(m, "PlaybackStateResp", "state") == "stopped");
    CHECK(x.at(1000).empty());

    // Audio without any song information.
    x.card.on_audio_started(x.t);
    CHECK(x.at(0).empty());
    m = x.at(800);
    CHECK(value(m, "NowPlayingItemDidChange", "songName") == "CarPlay");
    CHECK(value(m, "NowPlayingItemDidChange", "artUri") == "http://c/none.jpg");
    std::printf("[PASS] test_card_and_car\n");
}

class FakeCarSocket {
public:
    FakeCarSocket() {
        listen_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(a);
        CHECK(::bind(listen_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && ::listen(listen_, 1) == 0);
        CHECK(::getsockname(listen_, reinterpret_cast<sockaddr*>(&a), &len) == 0);
        port = ::ntohs(a.sin_port);
    }
    ~FakeCarSocket() {
        if (fd_ >= 0) ::close(fd_);
        ::close(listen_);
    }
    void accept() {
        CHECK(readable(listen_, 5000));
        fd_ = ::accept(listen_, nullptr, nullptr);
        buf_.clear();
        std::string req;
        while (req.find("\r\n\r\n") == std::string::npos) CHECK(receive(req, 2000));
        const std::string ok = "HTTP/1.1 101 Switching Protocols\r\n\r\n";
        CHECK(::send(fd_, ok.data(), ok.size(), 0) == static_cast<ssize_t>(ok.size()));
    }
    void drop() {
        ::close(fd_);
        fd_ = -1;
    }
    void send(const std::string& json) {
        CHECK(json.size() < 126);
        const std::string f = std::string("\x81") + static_cast<char>(json.size()) + json;
        CHECK(::send(fd_, f.data(), f.size(), 0) == static_cast<ssize_t>(f.size()));
    }
    std::vector<std::string> collect(int ms) {
        std::vector<std::string> out;
        const uint64_t end = now_ms() + ms;
        for (uint64_t t = now_ms(); t < end; t = now_ms()) receive(buf_, static_cast<int>(end - t));
        for (;;) {
            if (buf_.size() < 2) break;
            const auto b = [&](size_t i) { return static_cast<uint8_t>(buf_[i]); };
            size_t len = b(1) & 0x7f, head = 2;
            if (len == 126) {
                if (buf_.size() < 4) break;
                len = b(2) << 8 | b(3);
                head = 4;
            }
            if (buf_.size() < head + 4 + len) break;
            std::string msg = buf_.substr(head + 4, len);
            for (size_t i = 0; i < len; ++i) msg[i] ^= buf_[head + (i & 3)];
            buf_.erase(0, head + 4 + len);
            out.push_back(std::move(msg));
        }
        return out;
    }
    uint16_t port = 0;

private:
    static bool readable(int fd, int ms) {
        pollfd p{fd, POLLIN, 0};
        return ::poll(&p, 1, ms) > 0;
    }
    bool receive(std::string& to, int ms) {
        if (!readable(fd_, ms)) return false;
        char tmp[4096];
        const ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
        CHECK(n > 0);
        to.append(tmp, static_cast<size_t>(n));
        return true;
    }
    int listen_ = -1, fd_ = -1;
    std::string buf_;
};


std::string http_get(uint16_t port, const std::string& path) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    a.sin_port = ::htons(port);
    CHECK(::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
    const std::string req = "GET " + path + " HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(::send(fd, req.data(), req.size(), 0) == static_cast<ssize_t>(req.size()));
    std::string out;
    char tmp[4096];
    for (ssize_t n; (n = ::recv(fd, tmp, sizeof(tmp), 0)) > 0;) out.append(tmp, static_cast<size_t>(n));
    ::close(fd);
    return out;
}

void test_media_panel() {
    FakeCarSocket car;
    uint16_t http_port = 0;
    { FakeCarSocket free_port; http_port = free_port.port; }
    std::atomic<int> keys{0};
    MediaPanelBridge panel(http_port, car.port);
    panel.set_callback([&](HidMediaKey) { ++keys; });
    panel.set_enabled(false);
    panel.start();
    car.accept();

    // Switched off: silent, and the car's buttons stay the car's.
    const Bytes jpeg_a = {0xff, 0xd8, 'a'}, jpeg_b = {0xff, 0xd8, 'b'};
    panel.update_now_playing(song("SongA", "A", "X"));
    panel.update_artwork(jpeg_a);
    panel.on_media_audio_started();
    CHECK(car.collect(200).empty());
    panel.set_enabled(true);
    auto msgs = car.collect(600);
    CHECK(count(msgs, "MediaItemSelected") == 1 && count(msgs, "SongA") > 0);
    const std::string url_a = value(msgs, "NowPlayingItemDidChange", "artUri");
    car.send("{\"method\":\"ToggleNext\"}");
    car.collect(100);
    CHECK(keys == 1);
    panel.set_enabled(false);
    msgs = car.collect(200);
    CHECK(msgs.size() == 1 && count(msgs, "\"stopped\"") == 1);
    car.send("{\"method\":\"ToggleNext\"}");
    CHECK(car.collect(200).empty() && keys == 1);
    panel.set_enabled(true);
    CHECK(count(car.collect(600), "MediaItemSelected") == 1);

    // A lyric line reaches the car without waiting for a polling interval.
    uint64_t slowest = 0;
    for (int i = 0; i < 20; ++i) {
        const std::string line = "line " + std::to_string(i);
        const uint64_t t0 = now_ms();
        panel.update_now_playing(song(line.c_str(), "SongA", "A"));
        while (count(car.collect(1), line) == 0) CHECK(now_ms() - t0 < 1000);
        slowest = std::max(slowest, now_ms() - t0);
        car.collect(70);
    }
    std::printf("       slowest lyric update: %llu ms\n", static_cast<unsigned long long>(slowest));
    CHECK(slowest < 40);

    // Each URL keeps meaning the same picture, also right after a skip.
    panel.update_now_playing(song("SongB", "B", "Y"));
    panel.update_artwork(jpeg_b);
    const std::string url_b = value(car.collect(200), "NowPlayingItemDidChange", "artUri");
    const auto path = [](const std::string& url) { return url.substr(url.find("/cover/")); };
    CHECK(url_a != url_b);
    const std::string a = http_get(http_port, path(url_a)), b = http_get(http_port, path(url_b));
    CHECK(a.find(" 200 ") != std::string::npos && a.substr(a.size() - 3) == "\xff\xd8""a");
    CHECK(b.find(" 200 ") != std::string::npos && b.substr(b.size() - 3) == "\xff\xd8""b");
    CHECK(http_get(http_port, "/cover/7.jpg").find(" 404 ") != std::string::npos);

    // The adapter restarts.
    car.drop();
    car.accept();
    msgs = car.collect(200);
    CHECK(count(msgs, "SongB") > 0 && count(msgs, "MediaItemSelected") == 0);
    panel.clear();
    CHECK(count(car.collect(200), "\"stopped\"") == 1);
    panel.stop();
    std::printf("[PASS] test_media_panel\n");
}

} // namespace

int main() {
    test_cover_store();
    test_card_songs_and_lyrics();
    test_card_and_car();
    test_media_panel();
    std::printf("ALL MEDIA UNIT TESTS PASSED!\n");
    return 0;
}
