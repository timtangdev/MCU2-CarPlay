#include "airplay/audio_stream.h"
#include "airplay/hap_crypto.h"
#include "airplay/hid.h"
#include "airplay/rtsp.h"
#include "apple/iap2_link.h"
#include "apple/mfi_auth.h"
#include "apple/usbmux_tcp.h"
#include "audio/audio_mixer.h"
#include "common/bplist.h"
#include "common/bytes.h"
#include "common/log.h"
#include "common/plist_xml.h"
#include "common/tlv8.h"
#include "net/lwip_stack.h"

extern "C" {
#include "usb/ncm_codec.h"
}

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}

#include <cmath>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <opus/opus.h>
#include <thread>
#include <utility>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        std::exit(1); \
    } \
} while (0)

using namespace carplay;

namespace {

void test_bplist() {
    PlistValue root = PlistValue::make_dict();
    root.set("name", PlistValue::make_string("Tesla CarPlay"));
    root.set("cn", PlistValue::make_string("中文测试"));
    root.set("flag_t", PlistValue::make_bool(true));
    root.set("flag_f", PlistValue::make_bool(false));
    root.set("port", PlistValue::make_int(7000));
    root.set("features", PlistValue::make_uint(0x615653aee2ULL));
    root.set("blob", PlistValue::make_data({0xde, 0xad, 0xbe, 0xef}));
    root.set("arr", PlistValue::make_array({
        PlistValue::make_int(1), PlistValue::make_string("two")
    }));

    Bytes enc = bplist_encode(root);
    auto dec = bplist_decode(enc);
    CHECK(dec.has_value());
    CHECK(dec->get("name")->as_string() == "Tesla CarPlay");
    CHECK(dec->get("cn")->as_string() == "中文测试");
    CHECK(dec->get("flag_t")->as_bool() == true);
    CHECK(dec->get("flag_f")->as_bool() == false);
    CHECK(dec->get("port")->as_int() == 7000);
    CHECK(dec->get("features")->as_uint() == 0x615653aee2ULL);
    CHECK(dec->get("blob")->data_val == (Bytes{0xde, 0xad, 0xbe, 0xef}));
    CHECK(dec->get("arr")->array_val.size() == 2);
    std::printf("[PASS] test_bplist\n");
}

void test_plist_xml() {
    PlistValue d = PlistValue::make_dict();
    d.set("Request", PlistValue::make_string("StartService"));
    d.set("Port", PlistValue::make_int(51234));
    d.set("EnableServiceSSL", PlistValue::make_bool(true));
    d.set("Cert", PlistValue::make_data({1, 2, 3, 4, 5}));

    std::string xml = plist_xml_encode(d);
    auto dec = plist_xml_decode(xml);
    CHECK(dec.has_value());
    CHECK(dec->get("Request")->as_string() == "StartService");
    CHECK(dec->get("Port")->as_int() == 51234);
    CHECK(dec->get("EnableServiceSSL")->as_bool() == true);
    CHECK(dec->get("Cert")->data_val == (Bytes{1, 2, 3, 4, 5}));
    std::printf("[PASS] test_plist_xml\n");
}

void test_tlv8() {
    Bytes big(400, 0x5a);
    Bytes enc = tlv8_encode({{0x06, {1}}, {0x03, big}});
    auto dec = tlv8_decode(enc);
    CHECK(dec[0x06] == (Bytes{1}));
    CHECK(dec[0x03] == big);
    std::printf("[PASS] test_tlv8\n");
}

void test_ncm_codec() {
    uint8_t eth[64];
    for (int i = 0; i < 64; ++i) eth[i] = static_cast<uint8_t>(i);
    uint8_t ntb[512];
    size_t blen = ntb16_build_single(ntb, sizeof(ntb), eth, sizeof(eth), 7);
    CHECK(blen > 64);

    struct Rx { Bytes got; int count = 0; } rx;
    int cnt = ntb16_parse(ntb, blen, [](const uint8_t* f, size_t l, void* c) {
        auto* r = static_cast<Rx*>(c);
        r->got.assign(f, f + l);
        r->count++;
    }, &rx);
    CHECK(cnt == 1 && rx.count == 1 && rx.got.size() == sizeof(eth));
    CHECK(std::memcmp(rx.got.data(), eth, sizeof(eth)) == 0);
    std::printf("[PASS] test_ncm_codec\n");
}

// No credentials come with the sources: without them loading must fail and nothing may be signed.
void test_mfi_auth_missing_credentials() {
    MfiAuth mfi;
    CHECK(!mfi.load("/nonexistent/certificate.p7b", "/nonexistent/identity.pk8"));
    CHECK(!mfi.is_loaded());
    const Bytes digest(32, 1);
    CHECK(mfi.sign_digest(digest.data(), digest.size()).empty());
    Bytes req(33);
    req[0] = 0x01;
    CHECK(mfi.handle_auth_setup(req.data(), req.size()).empty());
    std::printf("[PASS] test_mfi_auth_missing_credentials\n");
}

void test_hap_pair_verify_and_cipher() {
    AirPlayPairingStore store;
    CHECK(store.load_or_create("/tmp/test_carplay_hap_identity.properties"));
    auto ctrl_lt = ed25519_generate();
    store.put_controller("test-iphone-id", ctrl_lt.pub);

    // PairVerify M1 -> M2 -> M3 -> M4
    PairVerify pv(store);
    auto cli_eph = x25519_generate();
    Bytes m1 = tlv8_encode({{0x06, {1}}, {0x03, cli_eph.pub}});
    Bytes m2_raw = pv.handle(m1.data(), m1.size());
    auto m2 = tlv8_decode(m2_raw);
    CHECK(m2[0x06] == (Bytes{2}));
    CHECK(m2[0x03].size() == 32);

    Bytes acc_eph = m2[0x03];
    Bytes shared = x25519_shared(cli_eph.priv, acc_eph);
    Bytes enc_key = hkdf_sha512(shared, str_to_bytes("Pair-Verify-Encrypt-Salt"),
                                str_to_bytes("Pair-Verify-Encrypt-Info"), 32);
    auto m2_plain = chacha_open(enc_key, hap_nonce_label("PV-Msg02"),
                                m2[0x05].data(), m2[0x05].size());
    CHECK(m2_plain.has_value());

    Bytes cid = str_to_bytes("test-iphone-id");
    Bytes sig_msg;
    append_bytes(sig_msg, cli_eph.pub);
    append_bytes(sig_msg, cid);
    append_bytes(sig_msg, acc_eph);
    Bytes sig = ed25519_sign(ctrl_lt.priv, sig_msg);
    Bytes m3_sub = tlv8_encode({{0x01, cid}, {0x0a, sig}});
    Bytes m3_enc = chacha_seal(enc_key, hap_nonce_label("PV-Msg03"), m3_sub.data(), m3_sub.size());
    Bytes m3 = tlv8_encode({{0x06, {3}}, {0x05, m3_enc}});

    Bytes m4_raw = pv.handle(m3.data(), m3.size());
    auto m4 = tlv8_decode(m4_raw);
    CHECK(m4[0x06] == (Bytes{4}));
    CHECK(pv.is_verified());

    // ControlCipher roundtrip (accessory write -> client read)
    ControlCipher acc_cipher(pv.read_key(), pv.write_key());
    ControlCipher cli_cipher(pv.write_key(), pv.read_key());
    Bytes msg = str_to_bytes("RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: 0\r\n\r\n");
    Bytes enc = acc_cipher.encrypt(msg);
    Bytes dec;
    CHECK(cli_cipher.decrypt_append(enc.data(), enc.size(), dec));
    CHECK(dec == msg);
    std::printf("[PASS] test_hap_pair_verify_and_cipher\n");
}

void test_iap2_csm() {
    Iap2Builder b;
    b.add_string(0, "fe80::2").add_u32(2, 7000);
    Bytes wire = Iap2CsmFramer::encode_frame(0x4301, b.body());
    Iap2CsmFramer f;
    // Feed in fragmented chunks
    auto r1 = f.offer(wire.data(), 5);
    CHECK(r1.empty());
    auto r2 = f.offer(wire.data() + 5, wire.size() - 5);
    CHECK(r2.size() == 1 && r2[0].msg_id == 0x4301);
    auto params = iap2_parse_params(r2[0].payload);
    CHECK(iap2_param_string(*iap2_find_param(params, 0)) == "fe80::2");
    CHECK(read_u32_be(iap2_find_param(params, 2)->payload.data()) == 7000);
    std::printf("[PASS] test_iap2_csm\n");
}

void test_iap2_retransmit_timer() {
    Iap2LinkEngine us, phone;
    us.start(true, 0);
    phone.start(true, 0);
    for (int i = 0; i < 6; ++i) {
        const Bytes a = us.take_output(), b = phone.take_output();
        phone.feed(a.data(), a.size(), 0);
        us.feed(b.data(), b.size(), 0);
    }
    CHECK(us.send_control({1}, 1000));
    CHECK(!us.take_output().empty()); // lost
    CHECK(us.send_control({2}, 4000));
    CHECK(!us.take_output().empty()); // lost too
    us.advance_time(4999);
    CHECK(us.take_output().empty());
    us.advance_time(5000); // the first one is due although another was sent since
    CHECK(!us.take_output().empty());
    us.advance_time(7999);
    CHECK(us.take_output().empty());
    us.advance_time(8000);
    CHECK(!us.take_output().empty() && !us.is_dead());
    std::printf("[PASS] test_iap2_retransmit_timer\n");
}

// The phone's ACKs go out on the USB thread while other threads send data (a cover arriving while we
// answer it): every number must reach the phone in order, or it stops listening to that connection.
void test_usbmux_concurrent_send() {
    constexpr size_t kHead = 36;
    std::mutex mu;
    std::atomic<uint32_t> client_port{0};
    int frames = 0, out_of_order = 0;
    uint16_t next_mux = 0;
    uint32_t next_tcp = 0, last_ack = 0;
    UsbmuxHost host([&](const uint8_t* d, size_t len) {
        std::lock_guard<std::mutex> lk(mu);
        CHECK(len >= kHead);
        out_of_order += read_u16_be(d + 12) != next_mux;
        next_mux = static_cast<uint16_t>(read_u16_be(d + 12) + 1);
        const uint32_t seq = read_u32_be(d + 20), ack = read_u32_be(d + 24);
        const bool syn = d[29] & 0x02;
        out_of_order += seq != next_tcp || ack < last_ack;
        next_tcp = seq + static_cast<uint32_t>(len - kHead) + (syn ? 1 : 0);
        last_ack = ack;
        ++frames;
        if (syn) client_port = read_u16_be(d + 16);
        return true;
    });
    const auto from_phone = [&](uint32_t seq, uint8_t flags, size_t len) {
        Bytes f(kHead + len, 0);
        write_u32_be(f.data(), 6);
        write_u32_be(f.data() + 4, static_cast<uint32_t>(f.size()));
        write_u32_be(f.data() + 8, 0xFEEDFACEu);
        write_u16_be(f.data() + 18, static_cast<uint16_t>(client_port.load()));
        write_u32_be(f.data() + 20, seq);
        f[28] = 0x50;
        f[29] = flags;
        host.on_usb_rx(f.data(), f.size());
    };
    std::shared_ptr<UsbmuxTcpStream> stream;
    std::thread connecting([&] { stream = host.connect(1234, 5000); });
    while (client_port == 0) std::this_thread::yield();
    from_phone(0, 0x12, 0);
    connecting.join();
    CHECK(stream);

    constexpr int kRounds = 40000;
    std::thread usb([&] { for (int i = 0; i < kRounds; ++i) from_phone(1 + static_cast<uint32_t>(i) * 8, 0x10, 8); });
    std::thread other([&] { for (int i = 0; i < kRounds; ++i) CHECK(stream->send(Bytes(20, 1))); });
    usb.join();
    other.join();
    CHECK(frames >= 2 * kRounds);
    CHECK(out_of_order == 0);
    std::printf("[PASS] test_usbmux_concurrent_send (%d frames)\n", frames);
}

void test_audio_mixer_ducking() {
    AudioMixer mixer;
    AudioFormat main_fmt{AudioCodecKind::Lpcm, 48000, 2, 100, "media"};
    AudioFormat alt_fmt{AudioCodecKind::Lpcm, 48000, 2, 101, "alert"};
    mixer.stream_started(100, main_fmt);
    mixer.stream_started(101, alt_fmt);

    // Push 200ms (9600 frames) of constant +0.5 BE PCM on main and 0 on alt -> should duck down!
    Bytes main_be(9600 * 4);
    Bytes alt_be(9600 * 4, 0);
    for (size_t i = 0; i < 9600 * 2; ++i) {
        int16_t s = 16384; // +0.5
        main_be[i * 2] = static_cast<uint8_t>((s >> 8) & 0xff);
        main_be[i * 2 + 1] = static_cast<uint8_t>(s & 0xff);
    }
    mixer.push_payload(100, main_fmt, main_be.data(), main_be.size());
    mixer.push_payload(101, alt_fmt, alt_be.data(), alt_be.size());

    std::vector<int16_t> out(9600 * 2);
    CHECK(mixer.render_s16le(out.data(), 9600));
    // After 150ms ramp, last samples should be ducked to ~0.25 * 16384 = ~4096
    int16_t tail = out.back();
    CHECK(tail > 3800 && tail < 4400);
    std::printf("[PASS] test_audio_mixer_ducking (tail=%d ~ 4096)\n", tail);
}

void test_audio_mixer_drift_and_priming() {
    AudioMixer mixer;
    AudioFormat media_fmt{AudioCodecKind::Lpcm, 48000, 2, 100, "media"};
    mixer.stream_started(100, media_fmt);

    auto make_be_chunk = [](size_t frames, int16_t val) {
        Bytes b(frames * 4);
        for (size_t i = 0; i < frames * 2; ++i) {
            b[i * 2] = static_cast<uint8_t>((val >> 8) & 0xff);
            b[i * 2 + 1] = static_cast<uint8_t>(val & 0xff);
        }
        return b;
    };

    // 100ms (< 140ms media prime) should NOT be primed yet
    Bytes b100 = make_be_chunk(4800, 10000);
    mixer.push_payload(100, media_fmt, b100.data(), b100.size());
    CHECK(!mixer.has_primed_audio());

    // Push 40ms more -> reaches 140ms (6720 frames) -> primed!
    Bytes b40 = make_be_chunk(1920, 10000);
    mixer.push_payload(100, media_fmt, b40.data(), b40.size());
    CHECK(mixer.has_primed_audio());

    // Simulate 80ms initial ALSA prefill burst (4 x 20ms) -> 60ms remains intact, 0 underruns
    std::vector<int16_t> out(960 * 2);
    for (int i = 0; i < 4; ++i) CHECK(mixer.render_s16le(out.data(), 960));
    CHECK(mixer.main_underruns() == 0);
    CHECK(mixer.max_buffered_frames() == 2880);

    // Simulate 10 seconds (500 x 20ms) where consumer runs 0.15% faster than producer (958.56f in vs 960f out):
    // adaptive drift tracker should keep FIFO steady near ~80ms with ZERO underruns!
    double acc = 0.0;
    for (int step = 0; step < 500; ++step) {
        acc += 958.56; // -0.15% slower producer
        size_t push_f = static_cast<size_t>(acc);
        acc -= static_cast<double>(push_f);
        Bytes chunk = make_be_chunk(push_f, 12000);
        mixer.push_payload(100, media_fmt, chunk.data(), chunk.size());
        CHECK(mixer.render_s16le(out.data(), 960));
    }
    CHECK(mixer.main_underruns() == 0);
    size_t final_frames = mixer.max_buffered_frames();
    CHECK(final_frames >= 1200 && final_frames <= 6000);
    std::printf("[PASS] test_audio_mixer_drift_and_priming (underruns=0, final_buf=%zums)\n",
                final_frames * 1000 / 48000);
}

// Raw AAC-LC access units as the iPhone sends them over Wi-Fi: a tone on the left, silence on the right.
std::vector<Bytes> aac_tone(int rate, double hz, int units) {
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    CHECK(codec != nullptr);
    AVCodecContext* c = avcodec_alloc_context3(codec);
    c->sample_rate = rate;
    c->sample_fmt = AV_SAMPLE_FMT_FLTP;
    c->bit_rate = 192000;
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_channel_layout_default(&c->ch_layout, 2);
    CHECK(avcodec_open2(c, codec, nullptr) == 0);
    // What the decoder has to assume without being told: plain LC, this rate, stereo.
    CHECK(c->extradata_size >= 2 && c->extradata[0] == (rate == 44100 ? 0x12 : 0x11) &&
          c->extradata[1] == (rate == 44100 ? 0x10 : 0x90));
    AVFrame* f = av_frame_alloc();
    AVPacket* p = av_packet_alloc();
    std::vector<Bytes> out;
    for (int64_t n = 0; static_cast<int>(out.size()) < units; n += 1024) {
        f->nb_samples = 1024;
        f->format = c->sample_fmt;
        f->sample_rate = rate;
        f->pts = n;
        av_channel_layout_copy(&f->ch_layout, &c->ch_layout);
        CHECK(av_frame_get_buffer(f, 0) == 0);
        for (int i = 0; i < 1024; ++i) {
            reinterpret_cast<float*>(f->data[0])[i] = 0.5f * static_cast<float>(std::sin(2 * M_PI * hz * static_cast<double>(n + i) / rate));
            reinterpret_cast<float*>(f->data[1])[i] = 0;
        }
        CHECK(avcodec_send_frame(c, f) == 0);
        av_frame_unref(f);
        while (avcodec_receive_packet(c, p) == 0) {
            out.emplace_back(p->data, p->data + p->size);
            av_packet_unref(p);
        }
    }
    av_packet_free(&p);
    av_frame_free(&f);
    avcodec_free_context(&c);
    return out;
}

void test_audio_mixer_aac_over_wifi() {
    for (int rate : {48000, 44100}) {
        AudioMixer mixer;
        const AudioFormat fmt = AudioFormat::from_bits(rate == 48000 ? 0x800000 : 0x400000, 102, "media");
        CHECK(fmt.codec == AudioCodecKind::AacLc && fmt.sample_rate == rate);
        mixer.stream_started(102, fmt);
        const auto units = aac_tone(rate, 1000.0, 700); // about 15 seconds
        // As measured in the car: nothing for 420 ms, then all at once. And a phone clock 0.1% slow.
        std::vector<int16_t> out(960 * 2), left, right;
        size_t sent = 0;
        double due = 0;
        bool playing = false;
        for (int period = 0; period < 650; ++period) {
            due += 0.999 * rate / 50.0 / 1024.0; // units per 20 ms
            if (period % 21 == 20) while (sent < units.size() && sent < static_cast<size_t>(due)) {
                mixer.push_payload(102, fmt, units[sent].data(), units[sent].size());
                ++sent;
            }
            if (!playing && !(playing = mixer.has_primed_audio())) continue;
            mixer.render_s16le(out.data(), 960);
            for (int i = 0; i < 960; ++i) {
                left.push_back(out[i * 2]);
                right.push_back(out[i * 2 + 1]);
            }
        }
        CHECK(mixer.main_underruns() == 0);
        // One second from the middle: pitch, level, and the right channel stays quiet.
        CHECK(left.size() > 48000 * 10);
        const size_t from = 48000 * 8;
        int crossings = 0;
        double sum = 0, sum_r = 0;
        for (size_t i = from; i < from + 48000; ++i) {
            crossings += left[i - 1] < 0 && left[i] >= 0;
            sum += static_cast<double>(left[i]) * left[i];
            sum_r += static_cast<double>(right[i]) * right[i];
        }
        const double rms = std::sqrt(sum / 48000) / 32768.0, rms_r = std::sqrt(sum_r / 48000) / 32768.0;
        CHECK(crossings >= 990 && crossings <= 1010);
        CHECK(rms > 0.33 && rms < 0.38); // 0.5 / sqrt(2)
        CHECK(rms_r < 0.01);
        // Damaged packets are skipped, the stream goes on.
        const Bytes junk(100, 0xff);
        mixer.push_payload(102, fmt, junk.data(), junk.size());
        mixer.push_payload(102, fmt, units[0].data(), units[0].size());
        std::printf("[PASS] test_audio_mixer_aac_over_wifi (%d Hz: tone %d Hz, rms %.3f, no gaps)\n", rate, crossings, rms);
    }
}

// Dictation on the phone stops the music stream; afterwards it starts anew, in batches from the first
// moment. In the car this was heard as small gaps in the first seconds.
void test_audio_mixer_wifi_restart() {
    const auto units = aac_tone(48000, 1000.0, 600);
    const Bytes speech(960 * 2, 0);
    struct { int latency_ms, prime_ms; } cases[] = {{1000, 800}, {0, 800}, {200, 600}, {1500, 1300}, {9000, 2000}};
    for (const auto& c : cases) {
        // Wherever in the phone's rhythm the start falls: the first batch may be small or full.
        for (int phase : {0, 5, 11, 20}) {
            AudioMixer mixer;
            AudioFormat music = AudioFormat::from_bits(0x800000, 102, "media");
            music.latency_ms = c.latency_ms;
            const AudioFormat voice{AudioCodecKind::Lpcm, 48000, 1, 100, "speechrecognition"};
            std::vector<int16_t> out(960 * 2);
            for (int run = 0; run < 2; ++run) {
                mixer.stream_started(102, music);
                size_t sent = 0;
                int started_at = -1;
                for (int period = 0; period < 500; ++period) {
                    if ((period + phase) % 21 == 20) {
                        for (; sent < static_cast<size_t>((period + 1) * 960 / 1024); ++sent) {
                            mixer.push_payload(102, music, units[sent].data(), units[sent].size());
                        }
                    }
                    if (started_at < 0) {
                        if (!mixer.has_primed_audio()) continue;
                        started_at = period;
                        for (int i = 0; i < 3; ++i) mixer.render_s16le(out.data(), 960); // the sound card's share
                    }
                    CHECK(mixer.render_s16le(out.data(), 960)); // sound in every single period
                }
                CHECK(mixer.main_underruns() == 0);
                CHECK(started_at * 20 >= c.prime_ms - 60 && started_at * 20 <= c.prime_ms + 440);
                mixer.stream_stopped(102);
                mixer.stream_started(100, voice);
                for (int i = 0; i < 100; ++i) {
                    mixer.push_payload(100, voice, speech.data(), speech.size());
                    mixer.render_s16le(out.data(), 960);
                }
                mixer.stream_stopped(100);
            }
        }
    }
    std::printf("[PASS] test_audio_mixer_wifi_restart (music, dictation, music: no gaps)\n");
}

void test_rtsp_and_hid() {
    Bytes raw = str_to_bytes("GET /info RTSP/1.0\r\nCSeq: 7\r\nContent-Length: 4\r\n\r\nABCD");
    auto msgs = rtsp_parse_messages(raw);
    CHECK(msgs.size() == 1 && raw.empty());
    CHECK(msgs[0].method == "GET" && msgs[0].path == "/info");
    CHECK(bytes_to_str(msgs[0].body) == "ABCD");

    Bytes tr = airplay_hid::touch_report({{0, 500, 300, true}});
    CHECK(tr.size() == 12 && tr[1] == 1 && read_u16_le(tr.data() + 2) == 500 && read_u16_le(tr.data() + 4) == 300);
    std::printf("[PASS] test_rtsp_and_hid\n");
}

// Every 40th packet is lost, then ten at once: the sound goes on, and the buffer does not shrink.
void test_audio_mixer_lost_packets() {
    const auto units = aac_tone(48000, 1000.0, 1500);
    for (const bool told : {true, false}) {
        AudioMixer mixer;
        const AudioFormat fmt = AudioFormat::from_bits(0x800000, 102, "media");
        mixer.stream_started(102, fmt);
        std::vector<int16_t> out(960 * 2), left;
        size_t sent = 0;
        int lost = 0;
        bool playing = false;
        for (int period = 0; period < 1500; ++period) {
            if (period % 19 == 18) for (; sent < static_cast<size_t>((period + 1) * 960 / 1024); ++sent) {
                if (sent > 60 && (sent % 40 == 7 || (sent >= 700 && sent < 710))) { ++lost; continue; }
                mixer.push_payload(102, fmt, units[sent].data(), units[sent].size(), told ? lost : 0);
                lost = 0;
            }
            if (!playing && !(playing = mixer.has_primed_audio())) continue;
            mixer.render_s16le(out.data(), 960);
            for (int i = 0; i < 960; ++i) left.push_back(out[i * 2]);
        }
        if (!told) { // as it was: the test must be able to fail
            CHECK(mixer.main_underruns() > 0);
            continue;
        }
        CHECK(mixer.main_underruns() == 0);
        // Single losses: neither a dip nor a click. 1 kHz at half level moves by 2150 per sample at most.
        const size_t to = 48000 * 11;
        CHECK(left.size() > to);
        int step = 0;
        double quietest = 1.0;
        for (size_t i = 48000; i < to; i += 480) {
            double sum = 0;
            for (size_t k = i; k < i + 480; ++k) {
                sum += static_cast<double>(left[k]) * left[k];
                step = std::max(step, std::abs(left[k] - left[k - 1]));
            }
            quietest = std::min(quietest, std::sqrt(sum / 480) / 32768.0);
        }
        std::printf("[PASS] test_audio_mixer_lost_packets (quietest 10 ms: %.3f, largest step %d)\n", quietest, step);
        CHECK(quietest > 0.2);
        CHECK(step < 5000);
    }
    // Calls: the Opus decoder conceals.
    int err = 0;
    OpusEncoder* enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &err);
    CHECK(enc && err == OPUS_OK);
    AudioMixer mixer;
    const AudioFormat voice{AudioCodecKind::Opus, 48000, 1, 100, "telephony"};
    mixer.stream_started(100, voice);
    std::vector<float> pcm(960);
    uint8_t packet[1500];
    std::vector<int16_t> out(960 * 2);
    for (int n = 0, lost = 0; n < 500; ++n) {
        for (int i = 0; i < 960; ++i) pcm[static_cast<size_t>(i)] = 0.4f * static_cast<float>(std::sin(2 * M_PI * 300 * (n * 960 + i) / 48000.0));
        const int len = opus_encode_float(enc, pcm.data(), 960, packet, sizeof(packet));
        CHECK(len > 0);
        if (n > 10 && n % 25 == 0) ++lost;
        else mixer.push_payload(100, voice, packet, static_cast<size_t>(len), std::exchange(lost, 0));
        if (n >= 4 && n % 25 != 0) mixer.render_s16le(out.data(), 960);
        else if (n > 25) { // the lost one's share, one packet later
            mixer.render_s16le(out.data(), 480);
        }
    }
    CHECK(mixer.main_underruns() == 0);
    opus_encoder_destroy(enc);
    std::printf("[PASS] test_audio_mixer_lost_packets (Opus)\n");
}

struct FakeUdp : IUdpSocket {
    explicit FakeUdp(RecvCb cb) : recv(std::move(cb)) {}
    bool send_to_now(const Ip6Endpoint&, const uint8_t*, size_t) override { return true; }
    uint16_t local_port() const override { return 50100; }
    void close_now() override {}
    RecvCb recv;
};

void test_audio_stream_gaps() {
    struct FakeNet : INetStack {
        std::vector<std::shared_ptr<FakeUdp>> socks;
        void post(std::function<void()> fn) override { fn(); }
        std::shared_ptr<ITcpServer> listen_tcp(uint16_t, ITcpServer::AcceptCb) override { return nullptr; }
        std::string local_address() const override { return {}; }
        std::shared_ptr<IUdpSocket> bind_udp(uint16_t, IUdpSocket::RecvCb cb) override {
            socks.push_back(std::make_shared<FakeUdp>(std::move(cb)));
            return socks.back();
        }
    } net;
    const Bytes key(32, 7);
    AudioStream stream(net, key, AudioFormat{AudioCodecKind::Lpcm, 48000, 2, 102, "media"});
    std::vector<std::pair<int, int>> got; // number, lost before it
    stream.open(nullptr, [&](const uint8_t* p, size_t, uint32_t, int lost) { got.push_back({p[0], lost}); });
    const auto send = [&](uint16_t seq, uint8_t number, bool damaged = false) {
        Bytes packet(12, 0);
        write_u16_be(packet.data() + 2, seq);
        const Bytes nonce = hap_nonce_u64(number);
        Bytes sealed = chacha_seal(key, nonce, &number, 1, packet.data() + 4, 8);
        if (damaged) sealed[0] ^= 1;
        append_bytes(packet, sealed);
        append_bytes(packet, nonce.data() + 4, 8);
        net.socks[0]->recv(Ip6Endpoint{}, packet.data(), packet.size());
    };
    send(65534, 1);
    send(65535, 2);
    send(2, 3);          // 0 and 1 lost, over the end of the numbers
    send(1, 4);          // late: its place is filled
    send(2, 5);          // twice
    send(3, 6, true);    // damaged
    send(4, 7);
    CHECK((got == std::vector<std::pair<int, int>>{{1, 0}, {2, 0}, {3, 2}, {7, 1}}));
    got.clear();
    for (uint8_t i = 0; i < 20; ++i) send(static_cast<uint16_t>(40000 + i), static_cast<uint8_t>(20 + i)); // starts over
    CHECK(got.size() == 12 && got[0].second == 0 && got.back().second == 0);
    std::printf("[PASS] test_audio_stream_gaps\n");
}

void test_lwip_ipv6_stack() {
    LwipStack stack;
    int tx_frames = 0;
    stack.set_io([&](const uint8_t*, size_t) { ++tx_frames; return true; }, []() {});
    CHECK(stack.bring_up({0x02, 0x43, 0x50, 0x00, 0x00, 0x02}));
    auto srv = stack.listen_tcp(7000, [](std::shared_ptr<ITcpConn>) {});
    CHECK(srv != nullptr && srv->local_port() == 7000);
    auto udp = stack.bind_udp(0, [](const Ip6Endpoint&, const uint8_t*, size_t) {});
    CHECK(udp != nullptr && udp->local_port() >= 49152);
    // Advance timers across 1.2s so ip6_reass_tmr & nd6_tmr execute cleanly on x86_64
    uint64_t end = now_ms() + 1200;
    while (now_ms() < end) {
        stack.poll();
        struct timespec ts{0, 20000000};
        nanosleep(&ts, nullptr);
    }
    udp->close_now();
    srv->close_now();
    stack.bring_down();
    std::printf("[PASS] test_lwip_ipv6_stack (fe80::2 TCP:7000 + UDP + 1.2s timers OK)\n");
}

} // namespace

// Every microphone packet must fit into one Ethernet frame (IPv6 + UDP headers: 48 bytes).
static void test_mic_packet_size() {
    for (int rate : {8000, 16000, 24000, 48000}) {
        const int samples = rate * MicPacketizer::lpcm_frame_ms(rate) / 1000;
        MicPacketizer packetizer(Bytes(32, 7), 100);
        const Bytes pcm(static_cast<size_t>(samples) * 2, 1);
        CHECK(packetizer.seal(pcm.data(), pcm.size(), static_cast<uint32_t>(samples)).size() + 48 <= 1500);
    }
    CHECK(MicPacketizer::lpcm_frame_ms(24000) == 20 && MicPacketizer::lpcm_frame_ms(48000) == 10);
    std::printf("[PASS] test_mic_packet_size\n");
}

int main() {
    test_bplist();
    test_mic_packet_size();
    test_plist_xml();
    test_tlv8();
    test_ncm_codec();
    test_mfi_auth_missing_credentials();
    test_hap_pair_verify_and_cipher();
    test_iap2_csm();
    test_iap2_retransmit_timer();
    test_usbmux_concurrent_send();
    test_audio_mixer_ducking();
    test_audio_mixer_drift_and_priming();
    test_audio_mixer_aac_over_wifi();
    test_audio_mixer_wifi_restart();
    test_audio_mixer_lost_packets();
    test_audio_stream_gaps();
    test_rtsp_and_hid();
    test_lwip_ipv6_stack();
    std::printf("ALL PROTOCOL UNIT TESTS PASSED!\n");
    return 0;
}
