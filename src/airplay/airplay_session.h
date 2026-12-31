#pragma once

#include "airplay/audio_stream.h"
#include "airplay/hap_crypto.h"
#include "airplay/hid.h"
#include "airplay/iap_tunnel.h"
#include "airplay/ntp_clock.h"
#include "airplay/rtsp.h"
#include "airplay/screen_stream.h"
#include "apple/mfi_auth.h"
#include "common/bplist.h"
#include "common/display_layout.h"
#include "net/net_stack.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace carplay {

struct AirPlayViewArea {
    int width = 0;
    int height = 0;
    int origin_x = 0;
    int origin_y = 0;
};

struct AirPlayServerConfig {
    std::string device_name = "Tesla CarPlay";
    std::string model = "TeslaCarPlay1,1";
    std::string manufacturer = "Tesla";
    std::string device_id = "02:43:50:00:00:02";
    std::string bluetooth_id; // the car's Bluetooth address, for wireless; empty = device_id
    std::string source_version = "366.0";
    uint16_t port = 7000;
    int width_pixels = kCanvasWidth;
    int height_pixels = kCanvasHeight;
    int width_mm = kDisplaySizes[kDefaultDisplaySize - 1].w;
    int height_mm = kDisplaySizes[kDefaultDisplaySize - 1].h;
    int fps = 60;
    bool hevc = true;
    // false: no microphone, and phone calls are not offered either, so that the iPhone leaves them on
    // the car's own Bluetooth. It then plays music there as well: CarPlay is the picture only.
    bool microphone = true;
    std::vector<AirPlayViewArea> view_areas = {
        {kViewAreas[0].w, kViewAreas[0].h, 0, 0},
        {kViewAreas[1].w, kViewAreas[1].h, 0, 0},
        {kViewAreas[2].w, kViewAreas[2].h, 0, 0},
    };
    int initial_view_area = kViewAreaCard;
    // End the session when a phone that used to answer has been silent this long; 0 = never. For
    // Wi-Fi: on the cable the USB host notices.
    uint32_t peer_timeout_ms = 0;
    // Icon on the CarPlay home screen that brings up our own UI (180x180 PNG); empty = no icon.
    std::string oem_icon_label;
    Bytes oem_icon_png;
};

// Who a session is with. The ids are the phone's own and the same over the cable and over Wi-Fi.
struct SessionPhone {
    std::string name;
    std::string controller_id; // from pairing; proven by the phone's key
    std::string device_id;     // from SETUP: its Bluetooth address
};

struct AirPlayCallbacks {
    std::function<void(bool active, const SessionPhone& phone)> on_session_state;
    std::function<void(VideoCodec codec, const Bytes& extradata)> on_video_config;
    std::function<void(const Bytes& nalus)> on_video_frame;
    std::function<void(int stream_type, const AudioFormat& fmt)> on_audio_started;
    std::function<void(int stream_type, const AudioFormat& fmt, const uint8_t* payload, size_t len,
                       int lost)> on_audio_payload; // `lost`: packets missing right before this one
    std::function<void(int stream_type)> on_audio_stopped;
    std::function<void(const MicUplinkConfig& cfg)> on_mic_started;
    std::function<void()> on_mic_stopped;
    std::function<void()> on_host_ui; // the user tapped our icon on the CarPlay home screen
    // Wireless only: the phone moves its iAP2 link into the session. Unset = the stream is refused.
    std::function<void(std::shared_ptr<IapTunnel>)> on_iap_tunnel;
};

// Runs on the I/O thread of its network stack (lwIP on the cable, real sockets on Wi-Fi), without locks.
// External threads invoke thread-safe send_* methods which marshal via INetStack::post().
class AirPlayServer {
public:
    AirPlayServer(INetStack& stack, const MfiAuth& mfi, AirPlayPairingStore& store,
                  AirPlayServerConfig cfg, AirPlayCallbacks cbs);
    ~AirPlayServer();

    // Must be called on the I/O thread
    bool start_listening();
    void stop_listening();
    void poll_timers(uint64_t now_ms);
    void update_device_id(const std::string& mac);
    // The car's own Bluetooth address: how the phone knows that the hands-free device it is paired with
    // and this CarPlay receiver are one car, and so where to put a call.
    void update_bluetooth_id(const std::string& address);
    // Display options are part of /info, so they take effect with the next session.
    void configure_display(PhysicalSizeMm size, int fps, bool hevc);
    PlistValue build_info_plist() const;

    // Thread-safe controls (marshal onto the I/O thread)
    void send_touch(const std::vector<HidTouchContact>& contacts);
    void send_media_key(HidMediaKey key);
    void send_view_area(int index);
    void send_force_keyframe();
    void send_night_mode(bool night);
    void send_mic_packet(const Ip6Endpoint& dst, Bytes packet);

    bool is_session_active() const { return session_active_.load(std::memory_order_acquire); }

private:
    struct AudioMeta {
        int type = 0;
        AudioFormat fmt;
        uint64_t conn_id = 0;
        int latency_ms = 0;
        bool started = false;
        uint32_t first_sample = 0;
        uint64_t origin_ns = 0;
    };

    void accept_client(std::shared_ptr<ITcpConn> conn);
    void close_active_session();
    void on_ctrl_data(const uint8_t* data, size_t len);
    std::optional<PlistValue> setup_iap_tunnel(const PlistValue& entry);
    void close_iap_tunnel();
    RtspResponse handle_request(const RtspRequest& req);
    RtspResponse handle_info();
    RtspResponse handle_setup(const RtspRequest& req);
    RtspResponse handle_feedback();
    RtspResponse handle_command(const RtspRequest& req);
    RtspResponse handle_teardown(const RtspRequest& req);

    Bytes derive_stream_key(uint64_t conn_id, const char* label) const;
    bool send_ctrl_response(const RtspRequest& req, const RtspResponse& resp);
    bool send_event_command(const PlistValue& body);
    void send_hid_report_now(uint32_t uid, const Bytes& report);
    void on_event_data(const uint8_t* data, size_t len);

    INetStack& stack_;
    const MfiAuth& mfi_;
    AirPlayPairingStore& store_;
    AirPlayServerConfig cfg_;
    AirPlayCallbacks cbs_;

    std::shared_ptr<ITcpServer> rtsp_server_;
    std::shared_ptr<ITcpConn> ctrl_conn_;
    std::shared_ptr<ITcpServer> event_server_;
    std::shared_ptr<ITcpConn> event_conn_;
    std::shared_ptr<IUdpSocket> keepalive_sock_;
    std::shared_ptr<IUdpSocket> mic_tx_sock_;
    int mic_send_failures_ = 0;

    std::unique_ptr<PairSetup> pair_setup_;
    std::unique_ptr<PairVerify> pair_verify_;
    std::unique_ptr<ControlCipher> ctrl_cipher_;
    std::unique_ptr<ControlCipher> event_cipher_;
    Bytes ctrl_plain_buf_;
    Bytes event_plain_buf_;
    int event_cseq_ = 1;

    std::unique_ptr<NtpClock> ntp_;
    std::unique_ptr<ScreenStream> screen_stream_;
    std::map<int, std::unique_ptr<AudioStream>> audio_streams_;
    std::map<int, AudioMeta> audio_meta_;
    std::shared_ptr<IapTunnel> iap_tunnel_;
    bool announce_iap_tunnel_ = false; // once the phone has our SETUP answer
    uint64_t last_rx_ms_ = 0;
    bool mic_active_ = false;
    int mic_stream_type_ = -1;

    SessionPhone phone_;
    int pending_view_area_ = -1;
    std::atomic<bool> session_active_{false};
};

} // namespace carplay
