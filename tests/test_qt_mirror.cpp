#include "apple/qt_mirror_protocol.h"
#include "audio/audio_mixer.h"
#include "tesla/vehicle_state.h"
#include "usb/qt_mirror_client.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace carplay;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

namespace {

uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t rd64(const uint8_t* p) {
    return static_cast<uint64_t>(rd32(p)) | (static_cast<uint64_t>(rd32(p + 4)) << 32);
}

void push32(Bytes& b, uint32_t v) {
    b.push_back(v & 0xFF);
    b.push_back((v >> 8) & 0xFF);
    b.push_back((v >> 16) & 0xFF);
    b.push_back((v >> 24) & 0xFF);
}

void push64(Bytes& b, uint64_t v) {
    push32(b, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    push32(b, static_cast<uint32_t>(v >> 32));
}

bool load_file(const std::string& path, Bytes& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return !out.empty();
}

void test_descriptor_parser() {
    Bytes desc;
    // Device descriptor (18B)
    desc.insert(desc.end(), {18, 0x01, 0x00, 0x02, 0, 0, 0, 64, 0xac, 0x05, 0xa8, 0x12, 0, 0, 1, 2, 3, 2});
    // Config 1 (9B) + Interface 0 (9B, 0xFF/0xFE)
    desc.insert(desc.end(), {9, 0x02, 18, 0, 1, 1, 0, 0x80, 250});
    desc.insert(desc.end(), {9, 0x04, 0, 0, 0, 0xFF, 0xFE, 0x02, 0});
    // Config 7 (9B) + Interface 1 (USBMUX) + Interface 2 (Valeria 0xFF/0x2A, ep 0x83 IN / 0x04 OUT)
    desc.insert(desc.end(), {9, 0x02, 41, 0, 2, 7, 0, 0x80, 250});
    desc.insert(desc.end(), {9, 0x04, 1, 0, 2, 0xFF, 0xFE, 0x02, 0});
    desc.insert(desc.end(), {7, 0x05, 0x85, 0x02, 0x00, 0x02, 0});
    desc.insert(desc.end(), {7, 0x05, 0x02, 0x02, 0x00, 0x02, 0});
    desc.insert(desc.end(), {9, 0x04, 2, 0, 2, 0xFF, 0x2A, 0xFF, 0});
    desc.insert(desc.end(), {7, 0x05, 0x83, 0x02, 0x00, 0x02, 0});
    desc.insert(desc.end(), {7, 0x05, 0x04, 0x02, 0x00, 0x02, 0});

    QtUsbLayout layout = QtMirrorClient::parse_valeria_descriptors(desc.data(), desc.size());
    CHECK(layout.found);
    CHECK(layout.config_value == 7);
    CHECK(layout.iface_num == 2);
    CHECK(layout.ep_in == 0x83);
    CHECK(layout.ep_out == 0x04);
    CHECK(layout.mux_found);
    CHECK(layout.mux_iface == 1);
    CHECK(layout.mux_ep_in == 0x85);
    CHECK(layout.mux_ep_out == 0x02);
    std::printf("[PASS] descriptor_parser\n");
}

void test_handshake_and_sbuf() {
    std::vector<Bytes> sent;
    uint32_t got_w = 0, got_h = 0;
    Bytes got_avcc;
    Bytes got_video;
    Bytes got_audio;
    QtAudioConfig got_acfg;

    QtMirrorCallbacks cbs;
    cbs.send_usb = [&](const Bytes& p) { sent.push_back(p); };
    cbs.on_video_config = [&](uint32_t w, uint32_t h, const Bytes& avcc) {
        got_w = w; got_h = h; got_avcc = avcc;
    };
    cbs.on_video_frame = [&](const uint8_t* d, size_t n) { got_video.assign(d, d + n); };
    cbs.on_audio_config = [&](const QtAudioConfig& cfg) { got_acfg = cfg; };
    cbs.on_audio_frame = [&](const uint8_t* d, size_t n) { got_audio.assign(d, d + n); };

    QtMirrorProtocol proto(std::move(cbs), 1920, 1200);

    // 1. PING
    Bytes ping;
    push32(ping, 0x70696E67);
    push64(ping, 0x0000000100000000ULL);
    CHECK(proto.on_usb_payload(ping.data(), ping.size()));
    CHECK(sent.size() == 1);
    CHECK(sent[0].size() == 16);
    CHECK(rd32(sent[0].data()) == 16);
    CHECK(rd32(sent[0].data() + 4) == 0x70696E67);

    // 2. SYNC CWPA -> 2x HPD1 (219B) + CWPA reply (28B) + HPA1 (337B)
    sent.clear();
    Bytes cwpa;
    push32(cwpa, 0x73796E63);
    push64(cwpa, 1);
    push32(cwpa, 0x63777061);
    push64(cwpa, 0x1122334455667788ULL);
    push64(cwpa, 0x00000001135A74E0ULL);
    CHECK(proto.on_usb_payload(cwpa.data(), cwpa.size()));
    CHECK(sent.size() == 4);
    CHECK(sent[0].size() == 219);
    CHECK(sent[1].size() == 219);
    CHECK(sent[2].size() == 28);
    CHECK(rd32(sent[2].data() + 4) == 0x72706C79);
    CHECK(rd64(sent[2].data() + 8) == 0x1122334455667788ULL);
    CHECK(sent[3].size() == 337);

    // 3. SYNC CVRP -> NEED (20B) + CVRP reply (28B)
    sent.clear();
    Bytes cvrp;
    push32(cvrp, 0x73796E63);
    push64(cvrp, 1);
    push32(cvrp, 0x63767270);
    push64(cvrp, 0xAABBCCDDULL);
    push64(cvrp, 0x0000000102C16CA0ULL);
    CHECK(proto.on_usb_payload(cvrp.data(), cvrp.size()));
    CHECK(sent.size() == 2);
    CHECK(sent[0].size() == 20);
    CHECK(rd32(sent[0].data() + 16) == 0x6E656564);
    CHECK(sent[1].size() == 28);

    // 4. Synthetic ASYN FEED with FDSC (1920x1080 + avcC) + SDAT
    sent.clear();
    Bytes avcc = {0x01, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0x00, 0x04, 0x67, 0x64, 0x00, 0x28,
                  0x01, 0x00, 0x03, 0x68, 0xEE, 0x3C};
    auto box = [](uint32_t magic, const Bytes& body) {
        Bytes r;
        push32(r, static_cast<uint32_t>(8 + body.size()));
        push32(r, magic);
        r.insert(r.end(), body.begin(), body.end());
        return r;
    };
    auto idx_kv = [&](uint16_t k, const Bytes& val) {
        Bytes kb;
        push32(kb, 10); push32(kb, 0x6964786B);
        kb.push_back(k & 0xFF); kb.push_back((k >> 8) & 0xFF);
        kb.insert(kb.end(), val.begin(), val.end());
        return box(0x6B657976, kb);
    };
    Bytes inner_dict = box(0x64696374, idx_kv(105, box(0x64617476, avcc)));
    Bytes extn = box(0x6578746E, idx_kv(49, inner_dict));
    Bytes mdia_body; push32(mdia_body, 0x76696465);
    Bytes vdim_body; push32(vdim_body, 1920); push32(vdim_body, 1080);
    Bytes fdsc_body;
    auto append = [](Bytes& dst, const Bytes& src) { dst.insert(dst.end(), src.begin(), src.end()); };
    append(fdsc_body, box(0x6D646961, mdia_body));
    append(fdsc_body, box(0x7664696D, vdim_body));
    append(fdsc_body, extn);
    Bytes fdsc = box(0x66647363, fdsc_body);
    Bytes nalu_payload = {0x00, 0x00, 0x00, 0x04, 0x65, 0x88, 0x84, 0x00};
    Bytes sdat = box(0x73646174, nalu_payload);
    Bytes sbuf_body;
    append(sbuf_body, fdsc);
    append(sbuf_body, sdat);
    Bytes sbuf = box(0x73627566, sbuf_body);

    Bytes feed;
    push32(feed, 0x6173796E);
    push64(feed, 1);
    push32(feed, 0x66656564);
    append(feed, sbuf);
    CHECK(proto.on_usb_payload(feed.data(), feed.size()));
    CHECK(got_w == 1920 && got_h == 1080);
    CHECK(got_avcc == avcc);
    CHECK(got_video == nalu_payload);
    CHECK(sent.size() == 1 && sent[0].size() == 20);

    // 5. Stop packets -> HPA0 + HPD0
    auto stops = proto.build_stop_packets();
    CHECK(stops.size() == 2);
    CHECK(rd32(stops[0].data() + 16) == 0x68706130);
    CHECK(rd32(stops[1].data() + 16) == 0x68706430);
    (void)got_acfg;
    (void)got_audio;
    std::printf("[PASS] handshake_and_sbuf\n");
}

void test_vehicle_state_and_audio_le() {
    CHECK(VehicleStateMonitor::parse_cell_only("\"OnCellWithNoPremiumConnectivity\"\n") == 1);
    CHECK(VehicleStateMonitor::parse_cell_only("\"None\"") == 0);
    CHECK(VehicleStateMonitor::parse_cell_only("<invalid>") == -1 && VehicleStateMonitor::parse_cell_only("") == -1);
    CHECK(VehicleStateMonitor::parse_park_value("\"P\"\n") == 1);
    CHECK(VehicleStateMonitor::parse_park_value("\"Park\"") == 1);
    CHECK(VehicleStateMonitor::parse_park_value("1") == 1);
    CHECK(VehicleStateMonitor::parse_park_value("\"D\"") == 0);
    CHECK(VehicleStateMonitor::parse_park_value("\"R\"") == 0);
    CHECK(VehicleStateMonitor::parse_park_value("4") == 0);
    CHECK(VehicleStateMonitor::parse_park_value("\"SNA\"") == -1);

    CHECK(VehicleStateMonitor::parse_bool_value("\"true\"") == 1);
    CHECK(VehicleStateMonitor::parse_bool_value("\"Night\"") == 1);
    CHECK(VehicleStateMonitor::parse_bool_value("\"false\"") == 0);
    CHECK(VehicleStateMonitor::parse_bool_value("\"Day\"") == 0);

    AudioMixer mixer;
    AudioFormat fmt;
    fmt.codec = AudioCodecKind::Lpcm;
    fmt.sample_rate = 48000;
    fmt.channels = 2;
    fmt.stream_type = 100;
    fmt.audio_type = "media";
    fmt.lpcm_le = true;
    mixer.stream_started(100, fmt);
    Bytes pcm(8000 * 4, 0);
    for (size_t i = 0; i < 8000 * 2; ++i) {
        pcm[i * 2] = 0x00;
        pcm[i * 2 + 1] = 0x40; // +16384 in little-endian
    }
    mixer.push_payload(100, fmt, pcm.data(), pcm.size(), 0);
    std::vector<int16_t> out(256 * 2, 0);
    CHECK(mixer.render_s16le(out.data(), 256));
    CHECK(out[200 * 2] > 14000 && out[200 * 2] < 18000);
    std::printf("[PASS] vehicle_state_and_audio_le\n");
}

void test_skew_and_overflow() {
    // `rate` samples per second arrive with up to 8 ms of jitter; returns the local time at the end.
    const auto feed = [](QtSkewMeter& m, double seconds, double rate, double& sound, double local) {
        const double end = local + seconds;
        for (int i = 0; local < end; ++i) {
            m.add(sound / 48000.0, local + (i * 7 % 9) * 0.001);
            sound += 1024;
            local += 1024 / rate;
        }
        return local;
    };
    QtSkewMeter m;
    double sound = 0;
    double t = feed(m, 3, 48000, sound, 5);
    CHECK(m.rate() == 48000.0); // too early to tell
    t = feed(m, 40, 48000, sound, t);
    CHECK(std::fabs(m.rate() - 48000) < 10);
    t = feed(m, 30, 48000, sound, t + 11.6); // the phone was paused
    CHECK(std::fabs(m.rate() - 48000) < 10);
    QtSkewMeter slow;
    sound = 0;
    feed(slow, 60, 47976, sound, 0);
    CHECK(slow.rate() > 48010 && slow.rate() < 48040);
    QtSkewMeter wild;
    sound = 0;
    feed(wild, 60, 47000, sound, 0);
    CHECK(wild.rate() <= 48096.1);

    // Sound that keeps coming too fast is cut rarely, not with every packet.
    AudioMixer mixer;
    AudioFormat fmt;
    fmt.codec = AudioCodecKind::Lpcm;
    fmt.sample_rate = 48000;
    fmt.channels = 2;
    fmt.stream_type = 100;
    fmt.audio_type = "media";
    fmt.lpcm_le = true;
    mixer.stream_started(100, fmt);
    const Bytes pcm(1024 * 4, 0);
    std::vector<int16_t> out(960 * 2);
    for (int i = 0; i < 1000; ++i) {
        mixer.push_payload(100, fmt, pcm.data(), pcm.size(), 0);
        mixer.render_s16le(out.data(), 960);
    }
    CHECK(mixer.overflows() >= 1 && mixer.overflows() < 8);
    CHECK(mixer.max_buffered_frames() <= 24000);
    std::printf("[PASS] skew_and_overflow\n");
}

void test_real_fixtures(const std::string& dir) {
    std::vector<Bytes> sent;
    uint32_t vw = 0, vh = 0;
    Bytes avcc;
    size_t vbytes = 0, abytes = 0;
    QtMirrorCallbacks cbs;
    cbs.send_usb = [&](const Bytes& p) { sent.push_back(p); };
    cbs.on_video_config = [&](uint32_t w, uint32_t h, const Bytes& c) { vw = w; vh = h; avcc = c; };
    cbs.on_video_frame = [&](const uint8_t*, size_t n) { vbytes += n; };
    cbs.on_audio_frame = [&](const uint8_t*, size_t n) { abytes += n; };
    QtMirrorProtocol proto(std::move(cbs), 1920, 1200);

    Bytes cwpa, hpd1_ref, cvrp, feed, eat;
    CHECK(load_file(dir + "/cwpa-request1", cwpa));
    CHECK(load_file(dir + "/asyn-hpd1", hpd1_ref));
    CHECK(load_file(dir + "/cvrp-request", cvrp));
    CHECK(load_file(dir + "/asyn-feed", feed));
    CHECK(load_file(dir + "/asyn-eat", eat));

    // cwpa-request1 / cvrp-request / asyn-feed fixtures include the 4-byte length prefix
    CHECK(proto.on_usb_payload(cwpa.data() + 4, cwpa.size() - 4));
    CHECK(sent.size() == 4);
    CHECK(sent[0] == hpd1_ref); // BYTE-FOR-BYTE MATCH against real Apple/QVH HPD1!

    sent.clear();
    CHECK(proto.on_usb_payload(cvrp.data() + 4, cvrp.size() - 4));
    CHECK(sent.size() == 2);

    sent.clear();
    CHECK(proto.on_usb_payload(feed.data() + 4, feed.size() - 4));
    CHECK(vw > 0 && vh > 0);
    CHECK(!avcc.empty());
    CHECK(vbytes > 1000);
    CHECK(sent.size() == 1);

    // asyn-eat fixture starts directly with "nysa" (no 4-byte length prefix)
    CHECK(proto.on_usb_payload(eat.data(), eat.size()));
    CHECK(abytes > 0);
    std::printf("[PASS] real_fixtures (HPD1 byte-exact, feed %ux%u avcC=%zuB v=%zuB a=%zuB)\n",
                vw, vh, avcc.size(), vbytes, abytes);
}

} // namespace

int main(int argc, char** argv) {
    test_descriptor_parser();
    test_handshake_and_sbuf();
    test_vehicle_state_and_audio_le();
    test_skew_and_overflow();
    if (argc >= 3 && std::strcmp(argv[1], "--fixtures") == 0) {
        test_real_fixtures(argv[2]);
    }
    std::printf("ALL QT MIRROR TESTS PASSED\n");
    return 0;
}
