#pragma once

#include "airplay/audio_stream.h"
#include "audio/audio_mixer.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace carplay {

enum class AudioMode {
    Media1, // Default: media1_out_loop + AudiodService "enable chromium1 cabin"
    Media0, // Alternative: app_out_media + "enable teslabeats cabin"
};

class AudioEngine {
public:
    using MicPacketCb = std::function<void(const Ip6Endpoint& dst, Bytes packet)>;

    explicit AudioEngine(AudioMode mode = AudioMode::Media1);
    ~AudioEngine();

    void set_mic_callback(MicPacketCb cb);
    bool start();
    void stop();
    // Re-enable the audiod playback route if an external QtCar restart dropped it while audio
    // is still active (e.g. PlaidBox "refresh car UI"). Safe to call from any thread.
    void reassert_route();

    // Playback feed (thread-safe, called from AirPlay lwIP thread)
    void on_audio_started(int stream_type, const AudioFormat& fmt);
    void on_audio_payload(int stream_type, const AudioFormat& fmt, const uint8_t* data, size_t len, int lost);
    void on_audio_stopped(int stream_type);

    // On-demand microphone uplink (thread-safe)
    void start_mic(const MicUplinkConfig& cfg);
    void stop_mic();

    // How the microphone is doing, for the log and to warn the user. No sound is kept anywhere.
    struct MicReport {
        bool running = false;
        bool failed = false;       // could not be opened
        std::string audio_type;
        uint64_t ms = 0;           // since it was asked for
        uint64_t frames = 0, packets = 0, errors = 0;
        int peak = 0;              // since it was asked for, 0..32768
        int recent_peak = 0;       // since the last report
        double recent_rms = 0;
        // Even a quiet car makes some noise: nothing but zeros is no microphone signal.
        bool silent() const { return failed || peak == 0; }
    };
    MicReport mic_report();

private:
    void playback_loop();
    void mic_loop(MicUplinkConfig cfg);
    bool is_media1bridge_running() const;
    void set_tesla_audio_route(bool enable);

    AudioMode mode_;
    AudioMixer mixer_;
    MicPacketCb on_mic_packet_;

    std::atomic<bool> stop_{false};
    std::atomic<bool> route_enabled_{false};
    std::atomic<bool> use_chromium1_{true}; // false after the first miss: newer firmware only has `chromium`
    std::thread playback_thread_;

    std::mutex mic_mu_;
    std::atomic<bool> mic_stop_{true};
    std::thread mic_thread_;
    std::mutex mic_stats_mu_;
    MicReport mic_stats_;
    uint64_t mic_since_ = 0;
    double mic_square_sum_ = 0;
    uint64_t mic_square_n_ = 0;
};

} // namespace carplay
