#include "airplay/airplay_session.h"
#include "common/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace carplay {

namespace {
constexpr const char* kTag = "airplay";
constexpr const char* kMainUuid = "b7e6c5a0-1111-4000-8000-000000000001";
constexpr const char* kMimePlist = "application/x-apple-binary-plist";
constexpr const char* kMimePairing = "application/pairing+tlv8";
constexpr const char* kMimeOctet = "application/octet-stream";

constexpr int kStreamMainAudio = 100;
constexpr int kStreamAltAudio = 101;
constexpr int kStreamMainHighAudio = 102;
constexpr int kStreamMainScreen = 110;
constexpr int kStreamData = 130;
constexpr uint64_t kCarPlayFeatures = 0x615653aee2ULL;
} // namespace

AirPlayServer::AirPlayServer(INetStack& stack, const MfiAuth& mfi, AirPlayPairingStore& store,
                             AirPlayServerConfig cfg, AirPlayCallbacks cbs)
    : stack_(stack), mfi_(mfi), store_(store), cfg_(std::move(cfg)), cbs_(std::move(cbs)) {}

AirPlayServer::~AirPlayServer() {
    stop_listening();
}

void AirPlayServer::update_device_id(const std::string& mac) {
    if (!mac.empty()) cfg_.device_id = mac;
}

void AirPlayServer::update_bluetooth_id(const std::string& address) {
    if (!address.empty()) cfg_.bluetooth_id = address;
}

void AirPlayServer::configure_display(PhysicalSizeMm size, int fps, bool hevc) {
    cfg_.width_mm = size.w;
    cfg_.height_mm = size.h;
    cfg_.fps = fps;
    cfg_.hevc = hevc;
}

bool AirPlayServer::start_listening() {
    stop_listening();
    rtsp_server_ = stack_.listen_tcp(cfg_.port, [this](std::shared_ptr<ITcpConn> c) {
        accept_client(std::move(c));
    });
    if (!rtsp_server_) {
        LOGE(kTag, "failed to listen on RTSP port %u", cfg_.port);
        return false;
    }
    mic_tx_sock_ = stack_.bind_udp(0, [](const Ip6Endpoint&, const uint8_t*, size_t) {});
    LOGI(kTag, "AirPlay RTSP listening on %s port %u", stack_.local_address().c_str(), cfg_.port);
    return true;
}

void AirPlayServer::stop_listening() {
    close_active_session();
    if (rtsp_server_) { rtsp_server_->close_now(); rtsp_server_.reset(); }
    if (mic_tx_sock_) { mic_tx_sock_->close_now(); mic_tx_sock_.reset(); }
}

void AirPlayServer::poll_timers(uint64_t now) {
    if (ntp_) ntp_->poll_send(now);
    // The phone answers our clock requests every second, whatever is on screen. Only trust the
    // silence of one that has answered before.
    if (cfg_.peer_timeout_ms == 0 || !ntp_ || ntp_->last_rx_ms() == 0) return;
    const uint64_t heard = std::max(last_rx_ms_, ntp_->last_rx_ms());
    if (now > heard && now - heard >= cfg_.peer_timeout_ms) {
        LOGW(kTag, "nothing heard from the phone for %llu ms; ending the session",
             static_cast<unsigned long long>(now - heard));
        close_active_session();
    }
}

void AirPlayServer::accept_client(std::shared_ptr<ITcpConn> conn) {
    LOGI(kTag, "AirPlay RTSP client connected from %s", conn->remote_endpoint().str().c_str());
    close_active_session();

    ctrl_conn_ = std::move(conn);
    pair_setup_ = std::make_unique<PairSetup>(store_);
    pair_verify_ = std::make_unique<PairVerify>(store_);
    ntp_ = std::make_unique<NtpClock>(stack_);
    ctrl_cipher_.reset();
    event_cipher_.reset();
    ctrl_plain_buf_.clear();
    event_plain_buf_.clear();
    event_cseq_ = 1;
    phone_ = {};

    ctrl_conn_->set_callbacks(
        [this](const uint8_t* data, size_t len) { on_ctrl_data(data, len); },
        [this]() {
            LOGI(kTag, "AirPlay RTSP connection closed");
            close_active_session();
        });
}

void AirPlayServer::close_active_session() {
    bool was_active = session_active_.exchange(false);
    if (mic_active_) {
        mic_active_ = false;
        mic_stream_type_ = -1;
        if (cbs_.on_mic_stopped) cbs_.on_mic_stopped();
    }
    for (auto& kv : audio_streams_) {
        kv.second->close();
        if (cbs_.on_audio_stopped) cbs_.on_audio_stopped(kv.first);
    }
    audio_streams_.clear();
    audio_meta_.clear();

    close_iap_tunnel();
    if (screen_stream_) { screen_stream_->close(); screen_stream_.reset(); }
    if (ntp_) { ntp_->close(); ntp_.reset(); }
    if (keepalive_sock_) { keepalive_sock_->close_now(); keepalive_sock_.reset(); }
    if (event_conn_) {
        event_conn_->set_callbacks(nullptr, nullptr);
        event_conn_->close_now();
        event_conn_.reset();
    }
    if (event_server_) { event_server_->close_now(); event_server_.reset(); }
    if (ctrl_conn_) {
        ctrl_conn_->set_callbacks(nullptr, nullptr);
        ctrl_conn_->close_now();
        ctrl_conn_.reset();
    }
    ctrl_cipher_.reset();
    event_cipher_.reset();
    ctrl_plain_buf_.clear();
    event_plain_buf_.clear();

    if (was_active && cbs_.on_session_state) {
        cbs_.on_session_state(false, {});
    }
}

void AirPlayServer::close_iap_tunnel() {
    announce_iap_tunnel_ = false;
    if (iap_tunnel_) { iap_tunnel_->close(); iap_tunnel_.reset(); }
}

std::optional<PlistValue> AirPlayServer::setup_iap_tunnel(const PlistValue& entry) {
    std::string uuid = entry.get("clientTypeUUID") ? entry.get("clientTypeUUID")->as_string() : "";
    for (char& c : uuid) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (!cbs_.on_iap_tunnel || uuid != IapTunnel::kClientTypeUuid || !entry.get("seed")) {
        LOGI(kTag, "SETUP data stream refused (uuid='%s' seed=%d)", uuid.c_str(), entry.get("seed") ? 1 : 0);
        return std::nullopt;
    }
    Bytes key = derive_stream_key(entry.get("seed")->as_uint(), "DataStream-Output-Encryption-Key");
    if (key.size() != 32) return std::nullopt;

    close_iap_tunnel();
    auto tunnel = std::make_shared<IapTunnel>(stack_, std::move(key), [this](Bytes data) {
        stack_.post([this, d = std::move(data)]() {
            PlistValue params = PlistValue::make_dict();
            params.set("data", PlistValue::make_data(d));
            PlistValue cmd = PlistValue::make_dict();
            cmd.set("type", PlistValue::make_string("iAPSendMessage"));
            cmd.set("params", std::move(params));
            send_event_command(cmd);
        });
        return true;
    });
    const uint16_t port = tunnel->open();
    if (port == 0) return std::nullopt;
    iap_tunnel_ = std::move(tunnel);
    announce_iap_tunnel_ = true;
    LOGI(kTag, "SETUP iAP2 tunnel type=%d dataPort=%u", kStreamData, port);
    PlistValue sr = PlistValue::make_dict();
    sr.set("type", PlistValue::make_int(kStreamData));
    sr.set("streamID", PlistValue::make_int(1));
    sr.set("dataPort", PlistValue::make_int(port));
    if (const PlistValue* cid = entry.get("streamConnectionID")) {
        sr.set("streamConnectionID", PlistValue::make_uint(cid->as_uint()));
    }
    return sr;
}

void AirPlayServer::on_ctrl_data(const uint8_t* data, size_t len) {
    last_rx_ms_ = now_ms();
    if (ctrl_cipher_) {
        if (!ctrl_cipher_->decrypt_append(data, len, ctrl_plain_buf_)) {
            LOGE(kTag, "RTSP control channel decrypt failed");
            close_active_session();
            return;
        }
    } else {
        ctrl_plain_buf_.insert(ctrl_plain_buf_.end(), data, data + len);
    }

    auto msgs = rtsp_parse_messages(ctrl_plain_buf_);
    for (const auto& req : msgs) {
        if (req.method.compare(0, 5, "RTSP/") == 0 || req.method.compare(0, 5, "HTTP/") == 0) {
            continue;
        }
        bool activate_cipher_after = false;
        RtspResponse resp = handle_request(req);
        if (req.path == "/pair-verify" && pair_verify_ && pair_verify_->is_verified() && !ctrl_cipher_) {
            activate_cipher_after = true;
        }
        if (!send_ctrl_response(req, resp)) {
            close_active_session();
            return;
        }
        if (activate_cipher_after) {
            ctrl_cipher_ = std::make_unique<ControlCipher>(
                pair_verify_->read_key(), pair_verify_->write_key());
            LOGI(kTag, "AirPlay Pair-Verify COMPLETE, control channel encrypted!");
        }
        if (std::exchange(announce_iap_tunnel_, false)) cbs_.on_iap_tunnel(iap_tunnel_);
    }
}

bool AirPlayServer::send_ctrl_response(const RtspRequest& req, const RtspResponse& resp) {
    if (!ctrl_conn_ || ctrl_conn_->is_closed()) return false;
    Bytes wire = rtsp_build_response(req, resp);
    if (ctrl_cipher_) {
        wire = ctrl_cipher_->encrypt(wire);
    }
    return ctrl_conn_->send_now(wire.data(), wire.size());
}

RtspResponse AirPlayServer::handle_request(const RtspRequest& req) {
    LOGD(kTag, "RTSP %s %s (body=%zu)", req.method.c_str(), req.path.c_str(), req.body.size());

    if (req.method == "GET" && req.path == "/info") {
        return handle_info();
    }
    if (req.method == "POST" && req.path == "/auth-setup") {
        Bytes body = mfi_.handle_auth_setup(req.body.data(), req.body.size());
        if (body.empty()) return RtspResponse{"", 500, "", {}, {}};
        LOGI(kTag, "POST /auth-setup MFiSAP OK (%zuB)", body.size());
        return RtspResponse{"", 200, "", {{"Content-Type", kMimeOctet}}, std::move(body)};
    }
    if (req.method == "POST" && req.path == "/pair-setup") {
        Bytes body = pair_setup_->handle(req.body.data(), req.body.size());
        LOGI(kTag, "POST /pair-setup complete=%d (%zuB)", pair_setup_->is_complete() ? 1 : 0, body.size());
        return RtspResponse{"", 200, "", {{"Content-Type", kMimePairing}}, std::move(body)};
    }
    if (req.method == "POST" && req.path == "/pair-verify") {
        Bytes body = pair_verify_->handle(req.body.data(), req.body.size());
        return RtspResponse{"", 200, "", {{"Content-Type", kMimePairing}}, std::move(body)};
    }
    if (req.method == "SETUP") {
        return handle_setup(req);
    }
    if (req.method == "RECORD") {
        LOGI(kTag, "RTSP RECORD — CarPlay session LIVE!");
        if (!session_active_.exchange(true) && cbs_.on_session_state) {
            if (pair_verify_) phone_.controller_id = pair_verify_->controller_id();
            cbs_.on_session_state(true, phone_);
        }
        return RtspResponse{"", 200, "", {}, {}};
    }
    if (req.method == "POST" && req.path == "/feedback") {
        return handle_feedback();
    }
    if (req.method == "POST" && req.path == "/command") {
        return handle_command(req);
    }
    if (req.method == "TEARDOWN") {
        return handle_teardown(req);
    }
    if (req.method == "POST" && req.path == "/modes") {
        return RtspResponse{"", 200, "", {}, {}};
    }
    if (req.method == "GET_PARAMETER" || req.method == "SET_PARAMETER" || req.method == "FLUSH") {
        return RtspResponse{"", 200, "", {}, {}};
    }
    return RtspResponse{"", 200, "", {}, {}};
}

PlistValue AirPlayServer::build_info_plist() const {
    auto make_res = [](int id) {
        PlistValue r = PlistValue::make_dict();
        r.set("resourceID", PlistValue::make_int(id));
        r.set("transferType", PlistValue::make_int(1));
        r.set("transferPriority", PlistValue::make_int(100));
        r.set("takeConstraint", PlistValue::make_int(100));
        r.set("borrowConstraint", PlistValue::make_int(100));
        r.set("unborrowConstraint", PlistValue::make_int(100));
        return r;
    };

    PlistValue app_states = PlistValue::make_array();
    {
        PlistValue s = PlistValue::make_dict();
        s.set("appStateID", PlistValue::make_int(2));
        s.set("state", PlistValue::make_bool(false));
        app_states.array_val.push_back(std::move(s));
    }
    {
        PlistValue s = PlistValue::make_dict();
        s.set("appStateID", PlistValue::make_int(1));
        s.set("speechMode", PlistValue::make_int(-1));
        app_states.array_val.push_back(std::move(s));
    }
    {
        PlistValue s = PlistValue::make_dict();
        s.set("appStateID", PlistValue::make_int(3));
        s.set("state", PlistValue::make_bool(false));
        app_states.array_val.push_back(std::move(s));
    }

    PlistValue modes = PlistValue::make_dict();
    modes.set("resources", PlistValue::make_array({make_res(1), make_res(2)}));
    modes.set("appStates", std::move(app_states));

    auto make_lat = [](int type, const char* atype) {
        PlistValue e = PlistValue::make_dict();
        e.set("type", PlistValue::make_int(type));
        e.set("inputLatencyMicros", PlistValue::make_int(0));
        e.set("outputLatencyMicros", PlistValue::make_int(0));
        if (atype) e.set("audioType", PlistValue::make_string(atype));
        return e;
    };
    PlistValue latencies = PlistValue::make_array({
        make_lat(100, nullptr), make_lat(100, "default"), make_lat(100, "media"),
        make_lat(100, "speechRecognition"), make_lat(100, "alert"),
        make_lat(101, nullptr), make_lat(101, "default"), make_lat(102, "default"),
    });
    if (cfg_.microphone) latencies.array_val.push_back(make_lat(100, "telephony"));

    auto make_afmt = [](int type, const char* atype, uint64_t out_fmt, uint64_t in_fmt) {
        PlistValue e = PlistValue::make_dict();
        e.set("type", PlistValue::make_int(type));
        e.set("audioType", PlistValue::make_string(atype));
        e.set("audioOutputFormats", PlistValue::make_uint(out_fmt));
        if (in_fmt != 0) e.set("audioInputFormats", PlistValue::make_uint(in_fmt));
        return e;
    };
    const uint64_t pcm_voice = 0x3fcULL;
    const uint64_t pcm_48 = pcm_voice | 0xc000ULL;
    const uint64_t pcm_mono_48 = 0x154ULL | 0x4000ULL;
    const uint64_t opus = 0x70000000ULL;
    const uint64_t aac_48 = 0x800000ULL;
    const uint64_t in_pcm = cfg_.microphone ? pcm_mono_48 : 0ULL;
    const uint64_t in_voice = cfg_.microphone ? (pcm_mono_48 | opus) : 0ULL;

    PlistValue afmts = PlistValue::make_array({
        make_afmt(100, "compatibility", pcm_48, in_pcm),
        make_afmt(101, "compatibility", pcm_48, 0),
        make_afmt(100, "default", pcm_48 | opus, in_voice),
        make_afmt(100, "alert", pcm_48 | opus, 0),
        make_afmt(100, "media", pcm_48, 0),
        make_afmt(100, "speechRecognition", pcm_mono_48 | opus, in_voice),
        make_afmt(101, "default", pcm_48 | opus, 0),
        make_afmt(102, "media", aac_48, 0),
    });
    if (cfg_.microphone) afmts.array_val.push_back(make_afmt(100, "telephony", pcm_mono_48 | opus, in_voice));

    // Display entry with viewAreas (card + maximized)
    PlistValue areas = PlistValue::make_array();
    for (const auto& va : cfg_.view_areas) {
        PlistValue safe = PlistValue::make_dict();
        safe.set("widthPixels", PlistValue::make_int(va.width));
        safe.set("heightPixels", PlistValue::make_int(va.height));
        safe.set("originXPixels", PlistValue::make_int(va.origin_x));
        safe.set("originYPixels", PlistValue::make_int(va.origin_y));
        safe.set("drawUIOutsideSafeArea", PlistValue::make_bool(true));

        PlistValue a = PlistValue::make_dict();
        a.set("widthPixels", PlistValue::make_int(va.width));
        a.set("heightPixels", PlistValue::make_int(va.height));
        a.set("originXPixels", PlistValue::make_int(va.origin_x));
        a.set("originYPixels", PlistValue::make_int(va.origin_y));
        a.set("safeArea", std::move(safe));
        areas.array_val.push_back(std::move(a));
    }

    PlistValue disp = PlistValue::make_dict();
    disp.set("uuid", PlistValue::make_string(kMainUuid));
    disp.set("type", PlistValue::make_int(kStreamMainScreen));
    disp.set("maxFPS", PlistValue::make_int(cfg_.fps));
    disp.set("widthPixels", PlistValue::make_int(cfg_.width_pixels));
    disp.set("heightPixels", PlistValue::make_int(cfg_.height_pixels));
    disp.set("widthPhysical", PlistValue::make_int(cfg_.width_mm));
    disp.set("heightPhysical", PlistValue::make_int(cfg_.height_mm));
    disp.set("features", PlistValue::make_int(0x0a)); // high-fidelity touch + knobs
    disp.set("primaryInputDevice", PlistValue::make_int(1)); // touchscreen
    disp.set("viewAreas", std::move(areas));
    disp.set("initialViewArea", PlistValue::make_int(cfg_.initial_view_area));
    if (cfg_.view_areas.size() > 1) {
        disp.set("viewAreaTransitionControl", PlistValue::make_bool(true));
    }

    PlistValue info = PlistValue::make_dict();
    info.set("sourceVersion", PlistValue::make_string(cfg_.source_version));
    info.set("features", PlistValue::make_uint(kCarPlayFeatures));
    info.set("statusFlags", PlistValue::make_int(4));
    info.set("model", PlistValue::make_string(cfg_.model));
    info.set("manufacturer", PlistValue::make_string(cfg_.manufacturer));
    info.set("deviceID", PlistValue::make_string(cfg_.device_id));
    info.set("bluetoothIDs", PlistValue::make_array({PlistValue::make_string(
        cfg_.bluetooth_id.empty() ? cfg_.device_id : cfg_.bluetooth_id)}));
    info.set("name", PlistValue::make_string(cfg_.device_name));
    info.set("rightHandDrive", PlistValue::make_bool(false));
    info.set("keepAliveLowPower", PlistValue::make_bool(false));
    info.set("keepAliveSendStatsAsBody", PlistValue::make_bool(false));
    info.set("modes", std::move(modes));
    info.set("audioLatencies", std::move(latencies));
    info.set("audioFormats", std::move(afmts));
    info.set("extendedFeatures", PlistValue::make_array({
        PlistValue::make_string("vocoderInfo"),
        PlistValue::make_string("enhancedRequestCarUI"),
    }));
    info.set("displays", PlistValue::make_array({std::move(disp)}));
    PlistValue hid = PlistValue::make_array({
        airplay_hid::touch_device(cfg_.width_pixels, cfg_.height_pixels, kMainUuid),
        airplay_hid::knob_device(kMainUuid),
        airplay_hid::media_device(kMainUuid),
    });
    if (cfg_.microphone) hid.array_val.push_back(airplay_hid::telephony_device(kMainUuid));
    info.set("hidDevices", std::move(hid));
    if (cfg_.hevc) {
        info.set("hevcInfo", PlistValue::make_dict());
    }
    if (!cfg_.oem_icon_png.empty()) {
        PlistValue icon = PlistValue::make_dict();
        icon.set("imageData", PlistValue::make_data(cfg_.oem_icon_png));
        icon.set("widthPixels", PlistValue::make_int(180));
        icon.set("heightPixels", PlistValue::make_int(180));
        icon.set("prerendered", PlistValue::make_bool(true));
        info.set("oemIconVisible", PlistValue::make_bool(true));
        info.set("oemIconLabel", PlistValue::make_string(cfg_.oem_icon_label));
        info.set("oemIcons", PlistValue::make_array({std::move(icon)}));
    }
    return info;
}

RtspResponse AirPlayServer::handle_info() {
    Bytes body = bplist_encode(build_info_plist());
    LOGI(kTag, "GET /info -> %zuB (%dx%d@%dfps, %zu viewAreas)",
         body.size(), cfg_.width_pixels, cfg_.height_pixels, cfg_.fps, cfg_.view_areas.size());
    return RtspResponse{"", 200, "", {{"Content-Type", kMimePlist}}, std::move(body)};
}

Bytes AirPlayServer::derive_stream_key(uint64_t conn_id, const char* label) const {
    if (!pair_verify_ || pair_verify_->shared_secret().size() != 32) return {};
    std::string salt = "DataStream-Salt" + std::to_string(conn_id);
    return hkdf_sha512(pair_verify_->shared_secret(), str_to_bytes(salt), str_to_bytes(label), 32);
}

RtspResponse AirPlayServer::handle_setup(const RtspRequest& req) {
    auto opt = bplist_decode(req.body);
    if (!opt || opt->type != PlistValue::Type::Dict) {
        return RtspResponse{"", 400, "", {}, {}};
    }
    const PlistValue& dict = *opt;

    // Media stream SETUP
    if (const PlistValue* streams = dict.get("streams")) {
        PlistValue resp_streams = PlistValue::make_array();
        for (const auto& entry : streams->array_val) {
            int stype = static_cast<int>(entry.get("type") ? entry.get("type")->as_int() : -1);
            uint64_t cid = entry.get("streamConnectionID") ? entry.get("streamConnectionID")->as_uint() : 0;

            if (stype == kStreamMainScreen) {
                Bytes key = derive_stream_key(cid, "DataStream-Output-Encryption-Key");
                if (key.size() == 32) {
                    screen_stream_ = std::make_unique<ScreenStream>(stack_, key);
                    uint16_t port = screen_stream_->open(
                        [this](VideoCodec codec, const Bytes& extra) {
                            if (cbs_.on_video_config) cbs_.on_video_config(codec, extra);
                        },
                        [this](const Bytes& nalus) {
                            last_rx_ms_ = now_ms();
                            if (cbs_.on_video_frame) cbs_.on_video_frame(nalus);
                        },
                        [this]() {
                            LOGW(kTag, "Main ScreenStream ended");
                        });
                    if (port > 0) {
                        LOGI(kTag, "SETUP MainScreen type=110 dataPort=%u cid=%llu",
                             port, static_cast<unsigned long long>(cid));
                        PlistValue sr = PlistValue::make_dict();
                        sr.set("type", PlistValue::make_int(stype));
                        sr.set("dataPort", PlistValue::make_int(port));
                        resp_streams.array_val.push_back(std::move(sr));
                    }
                }
            } else if (stype == kStreamMainAudio || stype == kStreamAltAudio || stype == kStreamMainHighAudio) {
                Bytes key = derive_stream_key(cid, "DataStream-Output-Encryption-Key");
                std::string atype = entry.get("audioType") ? entry.get("audioType")->as_string("default") : "default";
                std::string atype_lo = atype;
                for (char& c : atype_lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                uint64_t fbits = entry.get("audioFormat") ? entry.get("audioFormat")->as_uint() : 0;
                int lat_ms = entry.get("audioLatencyMs") ? static_cast<int>(entry.get("audioLatencyMs")->as_int()) : 0;
                AudioFormat fmt = AudioFormat::from_bits(fbits, stype, atype_lo);
                fmt.latency_ms = lat_ms;

                // Tear down any existing stream of same type
                if (audio_streams_.count(stype)) {
                    audio_streams_[stype]->close();
                    audio_streams_.erase(stype);
                    if (cbs_.on_audio_stopped) cbs_.on_audio_stopped(stype);
                }
                if (mic_active_ && mic_stream_type_ == stype) {
                    mic_active_ = false;
                    mic_stream_type_ = -1;
                    if (cbs_.on_mic_stopped) cbs_.on_mic_stopped();
                }

                // Check if this stream carries a microphone uplink (any MainAudio stream with dataPort)
                std::optional<MicUplinkConfig> mic_cfg;
                if (cfg_.microphone && stype == kStreamMainAudio &&
                    (atype_lo == "telephony" || atype_lo == "speechrecognition" ||
                     atype_lo == "default" || atype_lo == "compatibility")) {
                    uint16_t mic_port = entry.get("dataPort")
                        ? static_cast<uint16_t>(entry.get("dataPort")->as_int()) : 0;
                    if (mic_port > 0 && ctrl_conn_) {
                        MicUplinkConfig mc;
                        mc.audio_type = atype_lo;
                        mc.codec = fmt.codec;
                        mc.sample_rate = fmt.sample_rate;
                        mc.channels = fmt.channels;
                        mc.payload_type = stype;
                        mc.peer = ctrl_conn_->remote_endpoint();
                        mc.peer.port = mic_port;
                        mc.key32 = derive_stream_key(cid, "DataStream-Input-Encryption-Key");
                        if (fmt.codec == AudioCodecKind::Opus) {
                            mc.frame_ms = 20;
                            mc.clock_rate = (fbits & 0x10000000ULL) ? 16000 :
                                            ((fbits & 0x20000000ULL) ? 24000 : 48000);
                            mc.opus_bitrate = (fbits & 0x40000000ULL) ? 96000 :
                                              ((fbits & 0x20000000ULL) ? 64000 : 48000);
                        } else {
                            int fpp = entry.get("framesPerPacket")
                                ? static_cast<int>(entry.get("framesPerPacket")->as_int()) : 0;
                            mc.frame_ms = (fpp > 0 && fmt.sample_rate > 0)
                                ? std::clamp(static_cast<int>(std::llround(fpp * 1000.0 / fmt.sample_rate)), 5, 60)
                                : MicPacketizer::lpcm_frame_ms(fmt.sample_rate);
                            mc.clock_rate = fmt.sample_rate;
                        }
                        if (mc.key32.size() == 32) mic_cfg = std::move(mc);
                    }
                }

                if (key.size() == 32) {
                    AudioMeta meta;
                    meta.type = stype;
                    meta.fmt = fmt;
                    meta.conn_id = cid;
                    meta.latency_ms = lat_ms;
                    audio_meta_[stype] = meta;

                    auto as = std::make_unique<AudioStream>(stack_, key, fmt);
                    auto [dport, cport] = as->open(
                        [this, stype, fmt](uint32_t first_sample) {
                            auto it = audio_meta_.find(stype);
                            if (it != audio_meta_.end()) {
                                it->second.started = true;
                                it->second.first_sample = first_sample;
                                it->second.origin_ns = now_ns();
                            }
                            if (cbs_.on_audio_started) cbs_.on_audio_started(stype, fmt);
                        },
                        [this, stype, fmt](const uint8_t* payload, size_t len, uint32_t, int lost) {
                            last_rx_ms_ = now_ms();
                            if (cbs_.on_audio_payload) cbs_.on_audio_payload(stype, fmt, payload, len, lost);
                        });
                    if (dport > 0 && cport > 0) {
                        audio_streams_[stype] = std::move(as);
                        LOGI(kTag, "SETUP Audio type=%d (%s) codec=%d %dHz/%dch data=%u ctrl=%u mic=%d latency=%dms",
                             stype, atype_lo.c_str(), static_cast<int>(fmt.codec),
                             fmt.sample_rate, fmt.channels, dport, cport, mic_cfg ? 1 : 0, lat_ms);
                        // Start car microphone uplink immediately on SETUP (do not wait for downlink audio,
                        // so silent Siri listening / voice dictation receives audio right away!)
                        if (mic_cfg) {
                            mic_active_ = true;
                            mic_stream_type_ = stype;
                            if (cbs_.on_mic_started) cbs_.on_mic_started(*mic_cfg);
                        }
                        PlistValue sr = PlistValue::make_dict();
                        sr.set("type", PlistValue::make_int(stype));
                        sr.set("dataPort", PlistValue::make_int(dport));
                        sr.set("controlPort", PlistValue::make_int(cport));
                        sr.set("streamConnectionID", PlistValue::make_uint(cid));
                        resp_streams.array_val.push_back(std::move(sr));
                    }
                }
            } else if (stype == kStreamData) {
                if (auto sr = setup_iap_tunnel(entry)) resp_streams.array_val.push_back(std::move(*sr));
            } else {
                LOGD(kTag, "SETUP ignoring stream type=%d", stype);
            }
        }
        PlistValue body = PlistValue::make_dict();
        body.set("streams", std::move(resp_streams));
        return RtspResponse{"", 200, "", {{"Content-Type", kMimePlist}}, bplist_encode(body)};
    }

    // Session SETUP (timingPort, eventPort, keepAlivePort, enabledFeatures)
    if (const PlistValue* n = dict.get("name")) {
        phone_.name = n->as_string();
        if (const PlistValue* id = dict.get("deviceID")) phone_.device_id = id->as_string();
        LOGI(kTag, "iPhone SETUP model='%s'",
             dict.get("model") ? dict.get("model")->as_string().c_str() : "");
    }

    uint16_t timing_port = ntp_->open();
    if (const PlistValue* pt = dict.get("timingPort")) {
        uint16_t peer_tp = static_cast<uint16_t>(pt->as_int());
        if (peer_tp > 0 && ctrl_conn_) {
            Ip6Endpoint ep = ctrl_conn_->remote_endpoint();
            ep.port = peer_tp;
            ntp_->start_peer(ep);
        }
    }

    // Open encrypted Event TCP listener
    event_server_ = stack_.listen_tcp(0, [this](std::shared_ptr<ITcpConn> ec) {
        LOGI(kTag, "AirPlay Event channel connected from %s", ec->remote_endpoint().str().c_str());
        if (event_conn_) event_conn_->close_now();
        event_conn_ = std::move(ec);
        if (!pair_verify_ || pair_verify_->shared_secret().size() != 32) {
            event_conn_->close_now();
            return;
        }
        Bytes wkey = hkdf_sha512(pair_verify_->shared_secret(), str_to_bytes("Events-Salt"),
                                 str_to_bytes("Events-Write-Encryption-Key"), 32);
        Bytes rkey = hkdf_sha512(pair_verify_->shared_secret(), str_to_bytes("Events-Salt"),
                                 str_to_bytes("Events-Read-Encryption-Key"), 32);
        event_cipher_ = std::make_unique<ControlCipher>(std::move(rkey), std::move(wkey));
        event_plain_buf_.clear();
        event_conn_->set_callbacks(
            [this](const uint8_t* data, size_t len) { on_event_data(data, len); },
            [this]() {
                LOGI(kTag, "AirPlay Event channel closed");
                event_conn_.reset();
                event_cipher_.reset();
            });
        if (pending_view_area_ >= 0) {
            int idx = pending_view_area_;
            pending_view_area_ = -1;
            send_view_area(idx);
        }
    });
    uint16_t event_port = event_server_ ? event_server_->local_port() : 0;

    PlistValue resp = PlistValue::make_dict();
    resp.set("timingPort", PlistValue::make_int(timing_port));
    resp.set("eventPort", PlistValue::make_int(event_port));
    if (dict.get("keepAliveLowPower") && dict.get("keepAliveLowPower")->as_bool()) {
        keepalive_sock_ = stack_.bind_udp(0, [](const Ip6Endpoint&, const uint8_t*, size_t) {});
        if (keepalive_sock_) {
            resp.set("keepAlivePort", PlistValue::make_int(keepalive_sock_->local_port()));
        }
    }

    PlistValue feats = PlistValue::make_array();
    if (cfg_.hevc) feats.array_val.push_back(PlistValue::make_string("hevc"));
    // Without this the phone never opens the iAP2 tunnel (seen in the car).
    if (cbs_.on_iap_tunnel) feats.array_val.push_back(PlistValue::make_string("iAPChannel"));
    feats.array_val.push_back(PlistValue::make_string("viewAreas"));
    resp.set("enabledFeatures", std::move(feats));

    LOGI(kTag, "Session SETUP -> timingPort=%u eventPort=%u", timing_port, event_port);
    return RtspResponse{"", 200, "", {{"Content-Type", kMimePlist}}, bplist_encode(resp)};
}

RtspResponse AirPlayServer::handle_feedback() {
    if (audio_meta_.empty()) {
        return RtspResponse{"", 200, "", {}, {}};
    }
    PlistValue arr = PlistValue::make_array();
    uint64_t n_ns = now_ns();
    uint64_t s_ntp = ntp_ ? ntp_->synced_ntp() : 0;

    for (const auto& kv : audio_meta_) {
        const AudioMeta& m = kv.second;
        PlistValue e = PlistValue::make_dict();
        e.set("type", PlistValue::make_int(m.type));
        e.set("sampleRate", PlistValue::make_int(m.fmt.sample_rate));
        if (m.started) {
            double elapsed = std::max(0.0, static_cast<double>(n_ns - m.origin_ns) / 1e9 -
                                      static_cast<double>(m.latency_ms) / 1000.0);
            uint64_t sample_time = (static_cast<uint64_t>(m.first_sample) +
                                    static_cast<uint64_t>(std::llround(elapsed * m.fmt.sample_rate))) & 0xffffffffULL;
            e.set("streamConnectionID", PlistValue::make_uint(m.conn_id));
            e.set("timestamp", PlistValue::make_uint(s_ntp));
            e.set("timestampRawNs", PlistValue::make_uint(n_ns));
            e.set("sampleTime", PlistValue::make_uint(sample_time));
        }
        arr.array_val.push_back(std::move(e));
    }
    PlistValue body = PlistValue::make_dict();
    body.set("streams", std::move(arr));
    return RtspResponse{"", 200, "", {{"Content-Type", kMimePlist}}, bplist_encode(body)};
}

RtspResponse AirPlayServer::handle_command(const RtspRequest& req) {
    auto opt = bplist_decode(req.body);
    if (opt && opt->type == PlistValue::Type::Dict) {
        std::string type = opt->get("type") ? opt->get("type")->as_string() : "";
        LOGD(kTag, "RTSP /command type=%s", type.c_str());
        if (type == "requestUI" && cbs_.on_host_ui) cbs_.on_host_ui();
    }
    return RtspResponse{"", 200, "", {}, {}};
}

RtspResponse AirPlayServer::handle_teardown(const RtspRequest& req) {
    std::vector<int> types;
    auto opt = bplist_decode(req.body);
    if (opt && opt->get("streams")) {
        for (const auto& e : opt->get("streams")->array_val) {
            if (e.get("type")) types.push_back(static_cast<int>(e.get("type")->as_int()));
        }
    }
    if (types.empty()) {
        for (auto& kv : audio_streams_) types.push_back(kv.first);
        if (screen_stream_) types.push_back(kStreamMainScreen);
        if (iap_tunnel_) types.push_back(kStreamData);
    }
    for (int t : types) {
        LOGI(kTag, "TEARDOWN stream type=%d", t);
        if (t == kStreamMainScreen) {
            if (screen_stream_) { screen_stream_->close(); screen_stream_.reset(); }
        } else if (t == kStreamData) {
            close_iap_tunnel();
        } else {
            if (mic_active_ && mic_stream_type_ == t) {
                mic_active_ = false;
                mic_stream_type_ = -1;
                if (cbs_.on_mic_stopped) cbs_.on_mic_stopped();
            }
            if (audio_streams_.count(t)) {
                audio_streams_[t]->close();
                audio_streams_.erase(t);
                if (cbs_.on_audio_stopped) cbs_.on_audio_stopped(t);
            }
            audio_meta_.erase(t);
        }
    }
    return RtspResponse{"", 200, "", {}, {}};
}

void AirPlayServer::on_event_data(const uint8_t* data, size_t len) {
    if (!event_cipher_ || !event_conn_) return;
    last_rx_ms_ = now_ms();
    if (!event_cipher_->decrypt_append(data, len, event_plain_buf_)) {
        LOGW(kTag, "Event channel decrypt failed");
        event_conn_->close_now();
        return;
    }
    auto msgs = rtsp_parse_messages(event_plain_buf_);
    for (const auto& m : msgs) {
        if (m.method.compare(0, 5, "RTSP/") == 0 || m.method.compare(0, 5, "HTTP/") == 0) continue;
        Bytes resp = rtsp_build_response(m, RtspResponse{"", 200, "", {}, {}});
        Bytes enc = event_cipher_->encrypt(resp);
        event_conn_->send_now(enc.data(), enc.size());
    }
}

bool AirPlayServer::send_event_command(const PlistValue& body) {
    if (!event_conn_ || !event_cipher_ || event_conn_->is_closed()) return false;
    Bytes pl = bplist_encode(body);
    Bytes req = rtsp_build_request("POST", "/command", event_cseq_++, kMimePlist, pl);
    Bytes enc = event_cipher_->encrypt(req);
    return event_conn_->send_now(enc.data(), enc.size());
}

void AirPlayServer::send_hid_report_now(uint32_t uid, const Bytes& report) {
    if (!event_conn_ || !event_cipher_) return;
    PlistValue cmd = PlistValue::make_dict();
    cmd.set("type", PlistValue::make_string("hidSendReport"));
    cmd.set("uuid", PlistValue::make_string(airplay_hid::uid_hex(uid)));
    cmd.set("hidReport", PlistValue::make_data(report));
    send_event_command(cmd);
}

void AirPlayServer::send_touch(const std::vector<HidTouchContact>& contacts) {
    Bytes report = airplay_hid::touch_report(contacts);
    bool log_first = false;
    static std::atomic<bool> first_touch_logged{false};
    if (!contacts.empty() && contacts[0].down && !first_touch_logged.exchange(true)) {
        log_first = true;
    }
    uint16_t fx = contacts.empty() ? 0 : contacts[0].x;
    uint16_t fy = contacts.empty() ? 0 : contacts[0].y;
    stack_.post([this, r = std::move(report), log_first, fx, fy]() {
        if (log_first) {
            LOGI(kTag, "first touch HID sent: (%u,%u) down=1 event_ready=%d",
                 fx, fy, (event_conn_ && event_cipher_) ? 1 : 0);
        }
        send_hid_report_now(airplay_hid::kTouchUid, r);
    });
}

void AirPlayServer::send_media_key(HidMediaKey key) {
    Bytes press = airplay_hid::media_report(key);
    Bytes rel = airplay_hid::media_report(HidMediaKey::Release);
    stack_.post([this, press, rel]() {
        send_hid_report_now(airplay_hid::kMediaUid, press);
        send_hid_report_now(airplay_hid::kMediaUid, rel);
    });
}

void AirPlayServer::send_view_area(int index) {
    stack_.post([this, index]() {
        if (index < 0 || index >= static_cast<int>(cfg_.view_areas.size())) return;
        if (!event_conn_ || !event_cipher_) {
            pending_view_area_ = index;
            return;
        }
        PlistValue adj = PlistValue::make_array();
        for (int i = 0; i < static_cast<int>(cfg_.view_areas.size()); ++i) {
            if (i != index) adj.array_val.push_back(PlistValue::make_int(i));
        }
        PlistValue params = PlistValue::make_dict();
        params.set("uuid", PlistValue::make_string(kMainUuid));
        params.set("viewAreaIndex", PlistValue::make_int(index));
        params.set("animationDurationMillis", PlistValue::make_int(250));
        params.set("adjacentViewAreas", std::move(adj));

        PlistValue cmd = PlistValue::make_dict();
        cmd.set("type", PlistValue::make_string("updateViewArea"));
        cmd.set("params", std::move(params));
        LOGI(kTag, "sending updateViewArea index=%d (%dx%d)",
             index, cfg_.view_areas[index].width, cfg_.view_areas[index].height);
        send_event_command(cmd);
    });
}

void AirPlayServer::send_force_keyframe() {
    stack_.post([this]() {
        PlistValue cmd = PlistValue::make_dict();
        cmd.set("type", PlistValue::make_string("forceKeyFrame"));
        send_event_command(cmd);
    });
}

void AirPlayServer::send_night_mode(bool night) {
    stack_.post([this, night]() {
        PlistValue params = PlistValue::make_dict();
        params.set("nightMode", PlistValue::make_bool(night));
        PlistValue cmd = PlistValue::make_dict();
        cmd.set("type", PlistValue::make_string("setNightMode"));
        cmd.set("params", std::move(params));
        send_event_command(cmd);
    });
}

void AirPlayServer::send_mic_packet(const Ip6Endpoint& dst, Bytes packet) {
    stack_.post([this, dst, p = std::move(packet)]() {
        if (mic_tx_sock_ && mic_tx_sock_->send_to_now(dst, p.data(), p.size())) return;
        // Not for every packet: 50 a second.
        if (mic_send_failures_++ % 250 == 0) {
            LOGW(kTag, "microphone packet could not be sent (%d so far)", mic_send_failures_);
        }
    });
}

} // namespace carplay
