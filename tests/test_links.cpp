// The two ways to connect a phone: who may when (LinkArbiter), whose session it is (SessionHub), and
// the wireless one end to end over loopback, with this program playing the iPhone.
#include "airplay/airplay_session.h"
#include "airplay/hap_crypto.h"
#include "airplay/rtsp.h"
#include "app/call_recovery.h"
#include "app/link_arbiter.h"
#include "app/session_hub.h"
#include "app/wireless_link.h"
#include "apple/iap2_session.h"
#include "common/bplist.h"
#include "common/log.h"
#include "common/tlv8.h"
#include "net/posix_stack.h"
#include "tesla/factory_bluetooth.h"
#include "wireless/iap2_wireless.h"

#include "fake_bsa.h"

#include <dlfcn.h>
#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        std::exit(1); \
    } \
} while (0)

using namespace carplay;

namespace {

bool eventually(const std::function<bool()>& ok, int ms = 3000) {
    for (const uint64_t end = now_ms() + ms; now_ms() < end; ::usleep(2000)) if (ok()) return true;
    return ok();
}

void test_call_recovery() {
    constexpr uint64_t ms = CallRecovery::kSilentMs;
    const auto call = [](CallRecovery& r) { // music, then a call over the car's Bluetooth
        r.on_playing(true);
        r.on_stream_started(100, true);
        r.on_stream_stopped(100);
        r.on_playing(false);
        r.on_car_call(true);
        r.on_car_call(false);
    };
    {
        CallRecovery r; // as seen in the car: playing again, but no stream
        call(r);
        CHECK(!r.due(1000) && !r.due(9000)); // paused: nothing to bring back
        r.on_playing(true);
        CHECK(!r.due(10000) && !r.due(10000 + ms - 1) && r.due(10000 + ms));
        CHECK(!r.due(20000) && !r.due(40000)); // once per call
        r.on_session_end();
        r.on_playing(true);
        CHECK(!r.due(50000) && !r.due(60000)); // and not again after the reconnect
        call(r);
        r.on_playing(true);
        CHECK(!r.due(70000) && r.due(70000 + ms)); // the next call counts anew
    }
    {
        CallRecovery r; // the music comes back by itself
        call(r);
        r.on_playing(true);
        CHECK(!r.due(1000));
        r.on_stream_started(100, true);
        CHECK(!r.due(9000));
        r.on_stream_stopped(100); // a pause later on is not the call's doing
        CHECK(!r.due(10000) && !r.due(20000));
    }
    {
        CallRecovery r; // no call: another output chosen on the phone is left alone
        r.on_playing(true);
        CHECK(!r.due(1000) && !r.due(9000));
        r.on_car_call(true); // nor during one
        CHECK(!r.due(10000) && !r.due(20000));
        r.on_car_call(false);
        CHECK(!r.due(21000));
        r.on_car_call(true); // redialled at once
        CHECK(!r.due(21000 + ms) && !r.due(40000));
        r.on_car_call(false);
        r.on_stream_started(100, false); // a call over CarPlay goes on
        CHECK(!r.due(41000) && !r.due(50000));
        r.on_stream_stopped(100);
        CHECK(!r.due(51000) && r.due(51000 + ms));
    }
}

void test_arbiter() {
    using P = LinkArbiter::Permit;
    LinkArbiter a;
    CHECK(a.wireless(0) == P::Off);
    a.cable_attached(0);
    CHECK(a.wireless(1) == P::Off);
    a.cable_detached(2);
    a.set_wireless_enabled(true);
    CHECK(a.wireless(2 + LinkArbiter::kReplugMs - 1) == P::Hold);
    CHECK(a.wireless(3000) == P::Go);
    // Plugged in: the cable goes first, for as long as CarPlay runs there.
    a.cable_attached(4000);
    CHECK(a.wireless(4000) == P::Hold);
    a.cable_phase(LinkPhase::Connecting, 4500);
    a.cable_session(true, 5000);
    {
        LinkArbiter b; // held back because of the car's own Bluetooth: others may connect meanwhile
        b.set_wireless_enabled(true);
        b.cable_attached(0);
        b.cable_phase(LinkPhase::Blocked, 100);
        CHECK(b.wireless(101) == P::Go);
        b.cable_phase(LinkPhase::Connecting, 5000); // it goes on
        CHECK(b.wireless(5001) == P::Hold);
    }
    CHECK(a.wireless(10000000) == P::Hold);
    a.cable_session(false, 10000000);
    CHECK(a.wireless(10000001) == P::Hold);
    // New settings: the cable reconnects, wireless does not jump in. Unplugging is another matter.
    a.cable_restarting(10000001);
    a.cable_detached(10000500);
    CHECK(a.wireless(10009000) == P::Hold && a.wireless(10010001) == P::Go);
    a.cable_attached(10020000);
    a.cable_detached(10021000);
    CHECK(a.wireless(10022999) == P::Hold && a.wireless(10023000) == P::Go);
    // Charging only, or never trusted: wireless comes back after a while...
    a.cable_attached(0);
    a.cable_phase(LinkPhase::WaitingTrust, 1000);
    CHECK(a.wireless(44999) == P::Hold && a.wireless(45000) == P::Go);
    // ...and gives way again once the user does tap "Trust".
    a.cable_phase(LinkPhase::Connecting, 60000);
    CHECK(a.wireless(60000) == P::Hold);
    a.cable_phase(LinkPhase::Failed, 61000);
    CHECK(a.wireless(61000) == P::Go);
    a.set_wireless_enabled(false);
    CHECK(a.wireless(61000) == P::Off);

    CHECK(wireless_retry_ms(0, 0) == 3000 && wireless_retry_ms(1, 0) == 3000 && wireless_retry_ms(2, 0) == 6000);
    CHECK(wireless_retry_ms(3, 0) == 12000 && wireless_retry_ms(4, 0) == 15000 && wireless_retry_ms(100000, 599999) == 15000);
    CHECK(wireless_retry_ms(5, 600000) == 48000 && wireless_retry_ms(6, 600000) == 60000 && wireless_retry_ms(100000, 1u << 31) == 60000);
    std::printf("[PASS] test_arbiter\n");
}

void test_hub_ownership() {
    std::vector<std::string> log;
    SessionHub* hub_ptr = nullptr;
    AirPlayCallbacks app;
    app.on_session_state = [&](bool on, const SessionPhone&) {
        log.push_back(std::string(hub_ptr->active_link() == LinkKind::Wired ? "wired" : "wireless") + (on ? "+" : "-"));
    };
    app.on_video_frame = [&](const Bytes&) { log.push_back("frame"); };
    app.on_audio_started = [&](int t, const AudioFormat&) { log.push_back("audio+" + std::to_string(t)); };
    app.on_audio_stopped = [&](int t) { log.push_back("audio-" + std::to_string(t)); };
    app.on_mic_started = [&](const MicUplinkConfig&) { log.push_back("mic+"); };
    app.on_mic_stopped = [&]() { log.push_back("mic-"); };
    SessionHub hub(app);
    hub_ptr = &hub;
    auto wired = hub.callbacks_for(LinkKind::Wired), air = hub.callbacks_for(LinkKind::Wireless);
    using L = std::vector<std::string>;
    const auto took = [&] { return std::exchange(log, {}); };

    air.on_session_state(true, {"x", "", ""});
    air.on_audio_started(100, {});
    air.on_mic_started({});
    air.on_video_frame({});
    wired.on_video_frame({}); // not its session
    CHECK((took() == L{"wireless+", "audio+100", "mic+", "frame"}));
    // The cable takes over: everything of the old session ends first, and its leftovers are ignored.
    wired.on_session_state(true, {"x", "", ""});
    CHECK((took() == L{"mic-", "audio-100", "wireless-", "wired+"}));
    air.on_video_frame({});
    air.on_audio_stopped(100);
    air.on_mic_stopped();
    air.on_session_state(false, {});
    CHECK(took().empty() && hub.active_link() == LinkKind::Wired);
    // Never the other way round.
    air.on_session_state(true, {"x", "", ""});
    air.on_audio_started(100, {});
    CHECK(took().empty());
    wired.on_session_state(false, {});
    CHECK((took() == L{"wired-"}) && hub.active_link() == LinkKind::None);
    // A connection that broke off before its session was up does not block the other link.
    wired.on_mic_started({});
    wired.on_audio_started(101, {});
    wired.on_mic_stopped();
    wired.on_audio_stopped(101);
    took();
    air.on_session_state(true, {"x", "", ""});
    CHECK((took() == L{"wireless+"}));
    hub.close();
    air.on_session_state(false, {});
    CHECK(took().empty());
    std::printf("[PASS] test_hub_ownership\n");
}

int dial(int type, uint16_t port, uint16_t* local = nullptr) {
    int fd = ::socket(AF_INET, type, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    ::inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (local) {
        CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
        socklen_t n = sizeof(a);
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n);
        *local = ntohs(a.sin_port);
    }
    a.sin_port = htons(port);
    if (port) CHECK(::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
    return fd;
}

template <typename T> T on_io(PosixNetStack& net, std::function<T()> fn) {
    std::promise<T> p;
    net.post([&] { p.set_value(fn()); });
    return p.get_future().get();
}

void test_posix_stack() {
    PosixNetStack net("127.0.0.1");
    std::atomic<int> ticks{0}, closed{0}, accepted{0};
    std::atomic<size_t> rx{0};
    net.set_tick([&] { ++ticks; }, 5);
    net.start();
    std::shared_ptr<ITcpServer> srv;
    std::shared_ptr<ITcpConn> conn;
    const auto accept = [&](std::shared_ptr<ITcpConn> c) {
        conn = std::move(c);
        ++accepted;
        conn->set_callbacks([&](const uint8_t*, size_t n) { rx += n; }, [&] { ++closed; });
    };
    const auto port = on_io<uint16_t>(net, [&] { srv = net.listen_tcp(0, accept); return srv->local_port(); });
    CHECK(port >= kPosixPortFirst && port <= kPosixPortLast); // what the firewall lets in
    // Two sockets never share a port, and a taken one is reported.
    const auto udp = on_io<std::vector<std::shared_ptr<IUdpSocket>>>(net, [&] {
        std::vector<std::shared_ptr<IUdpSocket>> v;
        for (int i = 0; i < 3; ++i) v.push_back(net.bind_udp(0, nullptr));
        v.push_back(net.bind_udp(v[0]->local_port(), nullptr));
        return v;
    });
    CHECK(udp[0]->local_port() != udp[1]->local_port() && udp[1]->local_port() != udp[2]->local_port());
    CHECK(udp[3] == nullptr);

    int fd = dial(SOCK_STREAM, port);
    CHECK(::send(fd, "hello", 5, 0) == 5);
    CHECK(eventually([&] { return rx == 5; }));
    CHECK(on_io<std::string>(net, [&] { return conn->remote_endpoint().str(); }).rfind("127.0.0.1:", 0) == 0);
    // More than the kernel takes at once arrives complete.
    const size_t big = 4 << 20;
    on_io<bool>(net, [&] { return conn->send_now(Bytes(big, 7).data(), big); });
    size_t got = 0;
    std::vector<char> buf(65536);
    while (got < big) {
        const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
        CHECK(n > 0);
        got += static_cast<size_t>(n);
    }
    // on_close fires once, whoever closes; not after the callbacks were taken away.
    on_io<bool>(net, [&] { conn->close_now(); conn->close_now(); return true; });
    CHECK(closed == 1);
    ::close(fd);
    fd = dial(SOCK_STREAM, port);
    CHECK(eventually([&] { return accepted == 2; }));
    ::close(fd);
    CHECK(eventually([&] { return closed == 2; }));
    fd = dial(SOCK_STREAM, port);
    CHECK(eventually([&] { return accepted == 3; }));
    on_io<bool>(net, [&] { conn->set_callbacks(nullptr, nullptr); conn->close_now(); srv->close_now();
                             for (int i = 0; i < 3; ++i) udp[i]->close_now();
                             return true; });
    CHECK(closed == 2 && ticks > 0);
    ::close(fd);
    net.stop();
    std::printf("[PASS] test_posix_stack\n");
}

// Just enough of an iPhone: one thread, everything over loopback sockets.
struct FakePhone {
    int ctrl = -1, event = -1, tunnel = -1, ntp = -1;
    uint16_t ntp_port = 0;
    bool answer_ntp = true;
    Bytes shared;
    std::unique_ptr<ControlCipher> ctrl_c, event_c, tunnel_c;
    Bytes ctrl_rx, event_rx;
    std::vector<std::string> commands; // seen on the event channel
    Bytes iap_rx;
    int cseq = 1;

    ~FakePhone() { for (int fd : {ctrl, event, tunnel, ntp}) if (fd >= 0) ::close(fd); }

    void pump(int ms) {
        pollfd p[3] = {{ctrl, POLLIN, 0}, {event, POLLIN, 0}, {ntp, POLLIN, 0}};
        if (::poll(p, 3, ms) <= 0) return;
        uint8_t buf[16384];
        if (p[0].revents) {
            const ssize_t n = ::recv(ctrl, buf, sizeof(buf), 0);
            if (n <= 0) { ::close(ctrl); ctrl = -1; return; }
            if (ctrl_c) CHECK(ctrl_c->decrypt_append(buf, static_cast<size_t>(n), ctrl_rx));
            else ctrl_rx.insert(ctrl_rx.end(), buf, buf + n);
        }
        if (p[1].revents) {
            const ssize_t n = ::recv(event, buf, sizeof(buf), 0);
            if (n <= 0) { ::close(event); event = -1; return; }
            CHECK(event_c->decrypt_append(buf, static_cast<size_t>(n), event_rx));
            for (const auto& m : rtsp_parse_messages(event_rx)) {
                const auto body = bplist_decode(m.body);
                CHECK(body && body->get("type"));
                const std::string type = body->get("type")->as_string();
                commands.push_back(type);
                if (type == "iAPSendMessage") append_bytes(iap_rx, body->get("params")->get("data")->data_val);
            }
        }
        if (p[2].revents) {
            sockaddr_in from{};
            socklen_t len = sizeof(from);
            const ssize_t n = ::recvfrom(ntp, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &len);
            if (n >= 32 && buf[1] == 0xd2 && answer_ntp) {
                Bytes r(buf, buf + 32);
                r[1] = 0xd3;
                std::copy(buf + 24, buf + 32, r.begin() + 8);
                ::sendto(ntp, r.data(), r.size(), 0, reinterpret_cast<sockaddr*>(&from), len);
            }
        }
    }

    Bytes request(const char* method, const char* path, const Bytes& body) {
        Bytes wire = rtsp_build_request(method, path, cseq++, "application/octet-stream", body);
        if (ctrl_c) wire = ctrl_c->encrypt(wire);
        CHECK(::send(ctrl, wire.data(), wire.size(), 0) == static_cast<ssize_t>(wire.size()));
        for (const uint64_t end = now_ms() + 3000; now_ms() < end;) {
            pump(20);
            CHECK(ctrl >= 0);
            const auto msgs = rtsp_parse_messages(ctrl_rx);
            if (!msgs.empty()) return msgs[0].body;
        }
        CHECK(!"no answer");
        return {};
    }

    void verify(const std::string& id, const Ed25519KeyPair& ltk) {
        const auto eph = x25519_generate();
        auto m2 = tlv8_decode(request("POST", "/pair-verify", tlv8_encode({{0x06, {1}}, {0x03, eph.pub}})));
        shared = x25519_shared(eph.priv, m2[0x03]);
        const Bytes enc = hkdf_sha512(shared, str_to_bytes("Pair-Verify-Encrypt-Salt"),
                                      str_to_bytes("Pair-Verify-Encrypt-Info"), 32);
        Bytes msg = eph.pub;
        append_str(msg, id);
        append_bytes(msg, m2[0x03]);
        const Bytes sub = tlv8_encode({{0x01, str_to_bytes(id)}, {0x0a, ed25519_sign(ltk.priv, msg)}});
        const Bytes sealed = chacha_seal(enc, hap_nonce_label("PV-Msg03"), sub.data(), sub.size());
        auto m4 = tlv8_decode(request("POST", "/pair-verify", tlv8_encode({{0x06, {3}}, {0x05, sealed}})));
        CHECK(m4[0x06] == Bytes{4} && !m4.count(0x07));
        ctrl_c = std::make_unique<ControlCipher>(key("Control-Salt", "Control-Read-Encryption-Key"),
                                                 key("Control-Salt", "Control-Write-Encryption-Key"));
    }
    Bytes key(const std::string& salt, const char* info) const {
        return hkdf_sha512(shared, str_to_bytes(salt), str_to_bytes(info), 32);
    }

    void setup_session() {
        ntp = dial(SOCK_DGRAM, 0, &ntp_port);
        PlistValue d = PlistValue::make_dict();
        d.set("name", PlistValue::make_string("Test iPhone"));
        d.set("deviceID", PlistValue::make_string("02:00:00:00:00:AA"));
        d.set("timingPort", PlistValue::make_int(ntp_port));
        const auto r = bplist_decode(request("SETUP", "rtsp://car/1", bplist_encode(d)));
        CHECK(r && r->get("eventPort"));
        // The phone only opens the iAP2 tunnel when it is announced here.
        bool announced = false;
        for (const auto& f : r->get("enabledFeatures")->array_val) announced |= f.as_string() == "iAPChannel";
        CHECK(announced);
        event = dial(SOCK_STREAM, static_cast<uint16_t>(r->get("eventPort")->as_int()));
        event_c = std::make_unique<ControlCipher>(key("Events-Salt", "Events-Write-Encryption-Key"),
                                                  key("Events-Salt", "Events-Read-Encryption-Key"));
        request("RECORD", "rtsp://car/1", {});
    }

    bool open_tunnel(const char* uuid) {
        const uint64_t seed = 0xfedcba9876543210ull;
        PlistValue e = PlistValue::make_dict();
        e.set("type", PlistValue::make_int(130));
        e.set("clientTypeUUID", PlistValue::make_string(uuid));
        e.set("seed", PlistValue::make_uint(seed));
        PlistValue d = PlistValue::make_dict();
        d.set("streams", PlistValue::make_array({e}));
        const auto r = bplist_decode(request("SETUP", "rtsp://car/1", bplist_encode(d)));
        CHECK(r && r->get("streams"));
        if (r->get("streams")->array_val.empty()) return false;
        const PlistValue& s = r->get("streams")->array_val[0];
        CHECK(s.get("type")->as_int() == 130 && s.get("streamID")->as_int() == 1);
        tunnel = dial(SOCK_STREAM, static_cast<uint16_t>(s.get("dataPort")->as_int()));
        tunnel_c = std::make_unique<ControlCipher>(
            Bytes(), key("DataStream-Salt" + std::to_string(seed), "DataStream-Output-Encryption-Key"));
        return true;
    }
    void send_iap(const Bytes& bytes) {
        Bytes pkg(32, 0);
        write_u32_be(pkg.data(), static_cast<uint32_t>(32 + bytes.size()));
        std::copy_n("comm", 4, pkg.begin() + 16);
        append_bytes(pkg, bytes);
        const Bytes wire = tunnel_c->encrypt(pkg);
        // In pieces: packages do not arrive in one read either.
        for (size_t off = 0; off < wire.size(); off += 700) {
            const size_t n = std::min<size_t>(700, wire.size() - off);
            CHECK(::send(tunnel, wire.data() + off, n, 0) == static_cast<ssize_t>(n));
        }
    }
};

void test_wireless_session() {
    AirPlayPairingStore store;
    const std::string id_file = "/tmp/carplay_test_links_" + std::to_string(::getpid());
    CHECK(store.load_or_create(id_file));
    const auto phone_key = ed25519_generate();
    store.put_controller("PHONE", phone_key.pub);

    std::atomic<int> sessions{0}, ended{0};
    AirPlayCallbacks app;
    app.on_session_state = [&](bool on, const SessionPhone& p) {
        // What a phone is recognized by over the other link.
        CHECK(!on || (p.name == "Test iPhone" && p.controller_id == "PHONE" && p.device_id == "02:00:00:00:00:AA"));
        ++(on ? sessions : ended);
    };
    SessionHub hub(app);
    PosixNetStack net("127.0.0.1"), other_net("127.0.0.1");
    MfiAuth mfi;
    AirPlayServerConfig cfg;
    cfg.port = 0;
    cfg.peer_timeout_ms = 1500;
    cfg.bluetooth_id = "02:00:00:00:00:BB";
    for (int i = 0; i < 100 && cfg.port == 0; ++i) { // a free port of our own choice
        PosixNetStack probe("127.0.0.1");
        probe.start();
        const uint16_t p = static_cast<uint16_t>(20000 + (::getpid() * 7 + i * 131) % 20000);
        if (on_io<bool>(probe, [&] { auto s = probe.listen_tcp(p, nullptr); if (s) s->close_now(); return s != nullptr; })) cfg.port = p;
        probe.stop();
    }
    CHECK(cfg.port != 0);

    AirPlayCallbacks cbs = hub.callbacks_for(LinkKind::Wireless);
    std::mutex tunnel_mu;
    std::shared_ptr<IapTunnel> tunnel;
    cbs.on_iap_tunnel = [&](std::shared_ptr<IapTunnel> t) { std::lock_guard<std::mutex> lk(tunnel_mu); tunnel = std::move(t); };
    AirPlayServer srv(net, mfi, store, cfg, cbs), wired(other_net, mfi, store, cfg, hub.callbacks_for(LinkKind::Wired));
    srv.configure_display(display_size_mm(5), 30, false);
    net.set_tick([&] { srv.poll_timers(now_ms()); }, 5);
    net.start();
    CHECK(on_io<bool>(net, [&] { return srv.start_listening(); }));
    hub.attach(LinkKind::Wireless, &srv);
    hub.attach(LinkKind::Wired, &wired);
    hub.send_view_area(kViewAreaMaximized); // before there is a session: kept for it

    {
        FakePhone phone;
        phone.ctrl = dial(SOCK_STREAM, cfg.port);
        // The user's settings, not the defaults.
        const auto info = bplist_decode(phone.request("GET", "/info", {}));
        const PlistValue& disp = info->get("displays")->array_val[0];
        CHECK(disp.get("widthPhysical")->as_int() == 750 && disp.get("maxFPS")->as_int() == 30 && !info->get("hevcInfo"));
        CHECK(info->get("bluetoothIDs")->array_val[0].as_string() == "02:00:00:00:00:BB");
        phone.verify("PHONE", phone_key);
        phone.setup_session();
        CHECK(sessions == 1 && hub.active_link() == LinkKind::Wireless);

        const auto seen = [&](const char* c) { return std::count(phone.commands.begin(), phone.commands.end(), c); };
        // The view area kept for it also tells that the event channel is up: earlier input is dropped.
        CHECK(eventually([&] { phone.pump(5); return seen("updateViewArea") == 1; }));

        // Touch, keys and key frame requests reach this phone, not the idle wired server.
        hub.send_touch({{}});
        hub.send_media_key(HidMediaKey::NextTrack);
        hub.send_force_keyframe();
        CHECK(eventually([&] { phone.pump(5); return seen("hidSendReport") == 3 && seen("forceKeyFrame") == 1; }));

        // Song information over the tunnel.
        CHECK(!phone.open_tunnel("00000000-0000-0000-0000-000000000000"));
        CHECK(phone.open_tunnel("e9459fd0-bcad-4c45-820f-1e72447ef2f2"));
        const auto current = [&] { std::lock_guard<std::mutex> lk(tunnel_mu); return tunnel; };
        CHECK(eventually([&] { return current() != nullptr; }));
        wireless::Iap2WirelessConfig wcfg;
        wcfg.wifi_ssid = "DIRECT-xx";
        wcfg.wifi_passphrase = "secret12";
        Iap2CarPlayConfig icfg;
        icfg.wireless = wireless::Iap2WirelessBootstrap::tunnel_frames(wcfg);
        std::mutex np_mu;
        std::string title;
        std::atomic<bool> cancel{false}, done{false};
        std::thread runner([&] {
            Iap2SessionRunner r(*current(), mfi, icfg);
            r.set_callbacks(nullptr, [&](const NowPlayingInfo& np) { std::lock_guard<std::mutex> lk(np_mu); title = np.title; }, nullptr);
            r.run(cancel);
            done = true;
        });
        Iap2LinkEngine link;
        Iap2CsmFramer framer;
        link.start(false, now_ms());
        bool asked = false, identified = false;
        int subscriptions = 0;
        const auto send = [&](const Iap2Frame& f) { link.send_control(Iap2CsmFramer::encode_frame(f.msg_id, f.payload), now_ms()); };
        CHECK(eventually([&] {
            phone.pump(5);
            const Bytes in = std::exchange(phone.iap_rx, {});
            if (!in.empty()) link.feed(in.data(), in.size(), now_ms());
            link.advance_time(now_ms());
            while (auto ev = link.poll_event()) {
                if (ev->kind == Iap2LinkEngine::Event::Kind::Writable && ev->writable && !std::exchange(asked, true)) {
                    send(Iap2Builder().build(0x1d00));
                }
                if (ev->kind != Iap2LinkEngine::Event::Kind::Control) continue;
                for (const auto& f : framer.offer(ev->bytes.data(), ev->bytes.size())) {
                    CHECK(f.msg_id != 0xae03); // no power source update without a cable
                    if (f.msg_id == 0x1d01) {
                        identified = f.payload == icfg.wireless->identification.payload;
                        send(Iap2Builder().build(0x1d02));
                        send(Iap2Builder().build(0xaa05));
                    } else if (++subscriptions == 5) {
                        send(Iap2Builder().add_group(0, Iap2Builder().add_string(1, "晴天")).build(0x5001));
                    }
                }
            }
            const Bytes out = link.take_output();
            if (!out.empty()) phone.send_iap(out);
            std::lock_guard<std::mutex> lk(np_mu);
            return title == "晴天";
        }));
        CHECK(identified);

        // The phone vanishes without a word: no FIN, no answers. Nobody unplugs a cable for us.
        CHECK(eventually([&] { phone.pump(5); return on_io<bool>(net, [&] { return srv.is_session_active(); }); }, 100));
        for (const uint64_t end = now_ms() + 1200; now_ms() < end;) phone.pump(10); // answers the clock
        phone.answer_ntp = false;
        const uint64_t silent = now_ms();
        CHECK(eventually([&] { return ended == 1; }, 5000));
        CHECK(now_ms() - silent >= 400);
        CHECK(eventually([&] { return done.load(); })); // and the tunnel's reader is let go
        runner.join();
        CHECK(hub.active_link() == LinkKind::None);
    }

    // The next one connects as usual, and leaves properly.
    {
        FakePhone phone;
        phone.ctrl = dial(SOCK_STREAM, cfg.port);
        phone.verify("PHONE", phone_key);
        phone.setup_session();
        CHECK(sessions == 2);
    }
    CHECK(eventually([&] { return ended == 2; }));
    hub.attach(LinkKind::Wireless, nullptr);
    hub.send_touch({});
    net.stop();
    srv.stop_listening();
    ::unlink(id_file.c_str());
    std::printf("[PASS] test_wireless_session (AirPlay + iAP2 tunnel over loopback)\n");
}

// Without the car's Bluetooth library the worker can still show what it does around a session.
void test_wireless_link_states() {
    char dir[] = "/tmp/carplay_test_links_XXXXXX";
    CHECK(::mkdtemp(dir) != nullptr);
    const std::string bt_file = std::string(dir) + "/wireless_bt.properties";
    MfiAuth mfi;
    AirPlayPairingStore store;
    LinkArbiter arbiter;
    std::mutex mu;
    WirelessPhase phase = WirelessPhase::Off;
    WirelessLink::Params params;
    params.state_dir = dir;
    params.bluetooth = {[] { return 1; }, [] { return true; }}; // it is there, but there is no library to use it
    params.bluetooth_timing.error_ms = 300;
    params.bt_overlay_script = std::string(dir) + "/overlay.sh";
    { FILE* f = std::fopen(params.bt_overlay_script.c_str(), "w"); std::fprintf(f, "echo $1 >> %s/calls; exit 1\n", dir); std::fclose(f); }
    WirelessLink::Hooks hooks;
    hooks.permit = [&] { return arbiter.wireless(now_ms()); };
    hooks.on_status = [&](const WirelessStatus& s) { std::lock_guard<std::mutex> lk(mu); phase = s.phase; };
    const auto is = [&](WirelessPhase p) { return eventually([&] { std::lock_guard<std::mutex> lk(mu); return phase == p; }); };
    {
        WirelessLink link(mfi, store, {}, params, hooks);
        link.start();
        ::usleep(100000);
        CHECK(is(WirelessPhase::Off) && ::access((std::string(dir) + "/calls").c_str(), F_OK) != 0); // nothing touched
        arbiter.set_wireless_enabled(true);
        CHECK(is(WirelessPhase::NoPhone) && link.phones().empty());
        link.set_pairing(true);
        CHECK(is(WirelessPhase::Unavailable) || is(WirelessPhase::NoPhone));
        link.stop();
    }
    wireless::WirelessBtStore bt;
    wireless::PairedBtDevice dev;
    dev.addr = {1, 2, 3, 4, 5, 6};
    dev.name = "iPhone";
    bt.upsert(dev);
    CHECK(bt.save(bt_file));
    struct stat st{};
    CHECK(::stat(bt_file.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600); // holds Link Keys
    ::unlink((std::string(dir) + "/calls").c_str());
    {
        WirelessLink link(mfi, store, {}, params, hooks);
        CHECK(link.phones().size() == 1 && link.phones()[0].wireless_id == "bt:01:02:03:04:05:06" &&
              link.phones()[0].wired_id.empty());
        link.start();
        CHECK(is(WirelessPhase::Unavailable));
        CHECK(link.wait_closed(1000) && link.current_phone_id().empty());
        link.call_now(); // tries again right away, without running the script a second time
        ::usleep(900000);
        FILE* f = std::fopen((std::string(dir) + "/calls").c_str(), "r");
        CHECK(f != nullptr);
        int lines = 0;
        for (int c; (c = std::fgetc(f)) != EOF;) lines += c == '\n';
        std::fclose(f);
        CHECK(lines == 1);
        arbiter.cable_attached(now_ms());
        CHECK(is(WirelessPhase::Waiting));
        link.forget("bt:01:02:03:04:05:06");
        CHECK(is(WirelessPhase::NoPhone) && link.phones().empty());
        arbiter.set_wireless_enabled(false);
        CHECK(is(WirelessPhase::Off));
        const uint64_t t = now_ms();
        link.stop();
        CHECK(now_ms() - t < 500);
    }
    CHECK(!bt.load(bt_file) || bt.list().empty());
    {
        // Also paired with the car's own Bluetooth: not called, until it is gone there. Then our own
        // pairing goes as well, since the phone has forgotten this car.
        dev.link_key.fill(7);
        dev.has_link_key = true;
        bt.upsert(dev);
        CHECK(bt.save(bt_file));
        std::atomic<bool> listed{true};
        FactoryBluetooth factory(dir, [&](const std::string& id) { return id == "010203040506" && listed ? "(true,)" : "Unknown device"; });
        params.factory = &factory;
        std::mutex m2;
        WirelessStatus last;
        std::string unblocked;
        hooks.on_status = [&](const WirelessStatus& s) { std::lock_guard<std::mutex> lk(m2); last = s; };
        hooks.on_unblocked = [&](const std::string& id) { std::lock_guard<std::mutex> lk(m2); unblocked = id; };
        arbiter.cable_detached(0);
        arbiter.set_wireless_enabled(true);
        WirelessLink link(mfi, store, {}, params, hooks);
        link.start();
        CHECK(eventually([&] { std::lock_guard<std::mutex> lk(m2); return last.issue == WirelessIssue::FactoryPairing; }));
        { std::lock_guard<std::mutex> lk(m2); CHECK(last.phase == WirelessPhase::Unavailable && last.phone == "iPhone"); }
        ::usleep(1500000);
        CHECK(link.phones().size() == 1);
        listed = false;
        CHECK(eventually([&] { std::lock_guard<std::mutex> lk(m2); return last.phase == WirelessPhase::NoPhone; }, 5000));
        CHECK(link.phones().empty() && unblocked == "bt:01:02:03:04:05:06");
        link.stop();

        // The user is told as well if there is another phone, which is called all the same.
        wireless::PairedBtDevice other = dev;
        other.addr = {1, 2, 3, 4, 5, 7};
        other.name = "Other";
        wireless::WirelessBtStore two;
        two.upsert(other);
        two.upsert(dev);
        CHECK(two.save(bt_file));
        listed = true;
        bool told = false, called = false;
        hooks.on_status = [&](const WirelessStatus& s) {
            std::lock_guard<std::mutex> lk(m2);
            told = told || (s.issue == WirelessIssue::FactoryPairing && s.phone == "iPhone");
            called = called || s.issue == WirelessIssue::Bluetooth; // as far as it gets without the car
        };
        WirelessLink both(mfi, store, {}, params, hooks);
        both.start();
        CHECK(eventually([&] { std::lock_guard<std::mutex> lk(m2); return told && called; }, 8000));
        CHECK(both.phones().size() == 2);
        both.stop();
    }
    CHECK(std::system((std::string("rm -rf ") + dir).c_str()) == 0);
    std::printf("[PASS] test_wireless_link_states\n");
}

// The car's Bluetooth service comes and goes: the car sleeps, wakes up, or resets it.
void test_wireless_link_bluetooth() {
    void* lib = ::dlopen(FAKE_BSA, RTLD_NOW); // BsaClient finds it by its name from now on
    CHECK(lib != nullptr);
    FakeBsa& car = *reinterpret_cast<FakeBsa* (*)()>(::dlsym(lib, "fake_bsa"))();

    char dir[] = "/tmp/carplay_test_bt_XXXXXX";
    CHECK(::mkdtemp(dir) != nullptr);
    const std::string d = dir;
    wireless::WirelessBtStore bt;
    for (uint8_t i : {6, 7}) {
        wireless::PairedBtDevice dev;
        dev.addr = {1, 2, 3, 4, 5, i};
        dev.name = "iPhone";
        dev.has_link_key = true;
        bt.upsert(dev);
    }
    CHECK(bt.save(d + "/wireless_bt.properties"));
    { FILE* f = std::fopen((d + "/overlay.sh").c_str(), "w"); std::fprintf(f, "echo x >> %s/calls; [ -f %s/good ]\n", dir, dir); std::fclose(f); }
    const auto overlays = [&] {
        FILE* f = std::fopen((d + "/calls").c_str(), "r");
        int lines = 0;
        if (f) { for (int c; (c = std::fgetc(f)) != EOF;) lines += c == '\n'; std::fclose(f); }
        return lines;
    };

    MfiAuth mfi;
    AirPlayPairingStore store;
    LinkArbiter arbiter;
    arbiter.set_wireless_enabled(true);
    std::atomic<bool> stack{false};
    std::atomic<int> no_answer{0};
    std::mutex mu;
    WirelessStatus last;
    std::vector<WirelessIssue> issues;
    WirelessLink::Params params;
    params.state_dir = dir;
    params.bt_overlay_script = d + "/overlay.sh";
    params.overlay_retry_ms = 100;
    params.bluetooth = {[&] { return car.server.load(); }, [&] { return stack.load(); }};
    params.bluetooth_timing = {700, 100000, 10, 30000};
    params.upset_pauses_ms = {}; // see test_wireless_link_lost_key
    WirelessLink::Hooks hooks;
    hooks.permit = [&] { return arbiter.wireless(now_ms()); };
    hooks.on_no_answer = [&] { ++no_answer; };
    hooks.on_status = [&](const WirelessStatus& s) { std::lock_guard<std::mutex> lk(mu); last = s; issues.push_back(s.issue); };
    const auto shows = [&](WirelessPhase p, WirelessIssue i, int ms = 3000) {
        return eventually([&] { std::lock_guard<std::mutex> lk(mu); return last.phase == p && last.issue == i; }, ms);
    };
    using P = WirelessPhase;
    using I = WirelessIssue;

    WirelessLink link(mfi, store, {}, params, hooks);
    link.start();
    // Not there; then there, but not set up yet; then ready. Nobody disturbs it before that.
    CHECK(shows(P::Unavailable, I::BluetoothStarting));
    car.server = 1;
    ::usleep(300000);
    CHECK(shows(P::Unavailable, I::BluetoothStarting, 0) && car.opens == 0 && car.refused == 0 && overlays() == 0);
    stack = true;
    CHECK(shows(P::Waiting, I::None) && eventually([&] { return car.calls >= 1; }));
    CHECK(car.opens == 1);

    // The overlay failed: tried again, but not for ever.
    for (int i = 0; i < 40 && overlays() < 3; ++i) { link.connect_now(); ::usleep(100000); }
    CHECK(overlays() == 3);
    for (int i = 0; i < 4; ++i) { link.connect_now(); ::usleep(150000); }
    CHECK(overlays() == 3);

    // The user asks: every phone is called, and then there is one answer.
    ::usleep(300000);
    no_answer = 0;
    int calls = car.calls;
    link.connect_now();
    CHECK(eventually([&] { return no_answer == 1; }) && car.calls == calls + 2);
    ::usleep(300000);
    CHECK(no_answer == 1 && car.calls == calls + 2); // and a pause again

    // The car sleeps, during that pause. Seen at once, not at the next call; and no call goes nowhere.
    const int closes = car.closes, opens = car.opens;
    car.server = 0;
    stack = false;
    CHECK(shows(P::Unavailable, I::BluetoothStarting, 600) && car.closes == closes + 1);
    // It takes long: said, but still watched. Then it is used right away, whatever the pause was before.
    CHECK(shows(P::Unavailable, I::Bluetooth));
    calls = car.calls;
    car.server = 2;
    stack = true;
    const uint64_t back = now_ms();
    CHECK(eventually([&] { return car.calls > calls; }) && now_ms() - back < 1000);
    CHECK(shows(P::Waiting, I::None) && car.opens == opens + 1);

    // Started again so fast that nobody saw it gone: the old connection is not used any more.
    ::usleep(300000);
    calls = car.calls;
    car.server = 3;
    CHECK(eventually([&] { return car.calls > calls; }, 1000) && car.opens == opens + 2 && car.dead_calls == 0);

    // It goes away in the middle of a call.
    ::usleep(300000);
    car.ring_ms = 5000;
    calls = car.calls;
    link.connect_now();
    CHECK(eventually([&] { return car.calls > calls; }));
    const uint64_t gone = now_ms();
    car.server = 0;
    CHECK(shows(P::Unavailable, I::BluetoothStarting, 1000) && now_ms() - gone < 1000);
    car.ring_ms = 20;

    // It is there, but accepts nobody, or does not answer yet.
    car.refuses = true;
    car.server = 4;
    CHECK(eventually([&] { return car.refused > 0; }) && shows(P::Unavailable, I::Bluetooth));
    CHECK(car.refused <= 3); // not hammered
    car.refuses = false;
    car.server = 5;
    car.answers = false;
    const int before = car.opens;
    CHECK(eventually([&] { return car.opens > before; }));
    calls = car.calls;
    ::usleep(200000);
    CHECK(car.calls == calls);
    car.answers = true;
    CHECK(eventually([&] { return car.calls > calls; }));

    // Pairing waits as well, and starts over when the service goes away in the middle.
    car.server = 0;
    CHECK(shows(P::Unavailable, I::BluetoothStarting));
    link.set_pairing(true);
    CHECK(shows(P::Pairing, I::BluetoothStarting));
    link.set_pairing(false); // the user can give up
    CHECK(shows(P::Unavailable, I::BluetoothStarting) || shows(P::Unavailable, I::Bluetooth));
    car.server = 6;
    CHECK(shows(P::Waiting, I::None));
    link.set_pairing(true);
    CHECK(shows(P::Pairing, I::None) && eventually([&] { return car.listens == 1; }));
    { std::lock_guard<std::mutex> lk(mu); CHECK(last.car_name == "Tesla Model 3"); }
    car.server = 0;
    CHECK(shows(P::Pairing, I::BluetoothStarting));
    car.server = 7;
    CHECK(shows(P::Pairing, I::None) && eventually([&] { return car.listens == 2; }));
    car.server = 0;
    CHECK(shows(P::Unavailable, I::Bluetooth)); // too long: pairing ends
    car.server = 8;
    CHECK(shows(P::Waiting, I::None) && car.listens == 2);

    const uint64_t t = now_ms();
    link.stop();
    CHECK(now_ms() - t < 500 && car.dead_calls == 0);
    CHECK(std::system(("rm -rf " + d).c_str()) == 0);
    std::printf("[PASS] test_wireless_link_bluetooth\n");
}

// A phone that has forgotten the car is called once and then left alone; and a Bluetooth service that
// does not survive our calls gets longer and longer pauses.
void test_wireless_link_lost_key() {
    FakeBsa& car = *reinterpret_cast<FakeBsa* (*)()>(::dlsym(::dlopen(FAKE_BSA, RTLD_NOW), "fake_bsa"))();
    char dir[] = "/tmp/carplay_test_key_XXXXXX";
    CHECK(::mkdtemp(dir) != nullptr);
    const std::string path = std::string(dir) + "/wireless_bt.properties";
    wireless::WirelessBtStore bt;
    wireless::PairedBtDevice dev;
    dev.addr = {1, 2, 3, 4, 5, 6};
    dev.name = "iPhone";
    dev.has_link_key = true;
    bt.upsert(dev);
    CHECK(bt.save(path));

    MfiAuth mfi;
    AirPlayPairingStore store;
    LinkArbiter arbiter;
    arbiter.set_wireless_enabled(true);
    car.server = 50;
    car.ring_ms = 20;
    std::atomic<bool> forgot{true};
    std::atomic<int> marks{0};
    std::mutex mu;
    WirelessStatus last;
    WirelessLink::Params params;
    params.state_dir = dir;
    params.bluetooth = {[&] { return car.server.load(); }, [] { return true; }};
    params.lost_key = {[&] { ++marks; }, [&](const wireless::BdAddr&, const std::function<bool()>&) { return forgot.load(); }};
    params.upset_pauses_ms = {0, 1200, 3000};
    WirelessLink::Hooks hooks;
    hooks.permit = [&] { return arbiter.wireless(now_ms()); };
    hooks.on_status = [&](const WirelessStatus& s) { std::lock_guard<std::mutex> lk(mu); last = s; };
    const auto shows = [&](WirelessIssue i) {
        return eventually([&] { std::lock_guard<std::mutex> lk(mu); return last.issue == i; });
    };
    const auto stored = [&] { wireless::WirelessBtStore s; s.load(path); return s.find(dev.addr)->forgotten; };
    int calls = car.calls;
    {
        WirelessLink link(mfi, store, {}, params, hooks);
        link.start();
        CHECK(shows(WirelessIssue::PhoneForgot) && stored() && car.calls == calls + 1 && marks == 1);
        CHECK(last.phone == "iPhone" && last.phase == WirelessPhase::Unavailable);
        // Whatever happens to Bluetooth or on screen: not called again.
        car.server = 51;
        link.call_now();
        ::usleep(700000);
        CHECK(car.calls == calls + 1);
        // The user insists: once.
        link.connect_now();
        CHECK(eventually([&] { return car.calls == calls + 2; }) && shows(WirelessIssue::PhoneForgot));
        ::usleep(500000);
        CHECK(car.calls == calls + 2 && stored());
    }
    {
        // Remembered over a restart. This time it was only away.
        WirelessLink link(mfi, store, {}, params, hooks);
        link.start();
        CHECK(shows(WirelessIssue::PhoneForgot));
        ::usleep(300000);
        CHECK(car.calls == calls + 2);
        forgot = false;
        link.connect_now();
        CHECK(eventually([&] { return car.calls == calls + 3; }) && shows(WirelessIssue::None) && !stored());

        // Every call costs the car its Bluetooth, for a reason we do not know.
        const auto restart = [&] { // returns how long it took until the next call
            const int before = car.calls;
            car.server = car.server + 1;
            const uint64_t t = now_ms();
            CHECK(eventually([&] { return car.calls > before; }, 8000));
            return now_ms() - t;
        };
        ::usleep(100000);
        CHECK(restart() < 1100);
        ::usleep(100000);
        const uint64_t second = restart();
        CHECK(second >= 1190 && second < 2900);
        ::usleep(100000);
        link.call_now(); // looking at the page does not shorten it
        CHECK(restart() >= 2990);
    }
    car.server = 0;
    std::printf("[PASS] test_wireless_link_lost_key\n");
}

} // namespace

int main() {
    set_log_level(LogLevel::Error); // some tests provoke errors: those lines are expected
    test_call_recovery();
    test_arbiter();
    test_hub_ownership();
    test_posix_stack();
    test_wireless_session();
    test_wireless_link_states();
    test_wireless_link_bluetooth();
    test_wireless_link_lost_key();
    std::printf("ALL LINK UNIT TESTS PASSED!\n");
    return 0;
}
