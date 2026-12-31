#include "audio/audio_engine.h"
#include "audio/mic_conditioner.h"
#include "common/log.h"

#include <algorithm>
#include <alsa/asoundlib.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <opus/opus.h>
#include <sys/resource.h>
#include <unistd.h>

namespace carplay {

namespace {
constexpr const char* kTag = "audio";
constexpr size_t kPeriodFrames = 960;           // 20ms @ 48kHz
constexpr uint64_t kPeriodNs = 20'000'000ULL;   // 20ms pacing step
constexpr uint64_t kNudgeNs = 200'000ULL;       // ±0.2ms (±1%) gentle ALSA delay lock nudge
// `browser_voice` delivers speech at about -45 dBFS RMS (peaks -21 dBFS), too quiet for recognition.
constexpr double kBrowserVoiceGainDb = 18.0;

void sleep_until_monotonic_ns(uint64_t target_ns) {
    struct timespec ts;
    ts.tv_sec = static_cast<time_t>(target_ns / 1'000'000'000ULL);
    ts.tv_nsec = static_cast<long>(target_ns % 1'000'000'000ULL);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
}

bool run_audiod_stream(const char* scope, const char* cmd) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "dbus-send --system --print-reply --type=method_call "
                  "--dest=com.tesla.AudiodService /AudiodService "
                  "com.tesla.AudiodService.stream string:\"%s\" string:\"%s\" >/dev/null 2>&1",
                  scope, cmd);
    int rc = std::system(buf);
    if (rc != 0) {
        LOGW(kTag, "AudiodService.stream(%s, %s) failed rc=%d", scope, cmd, rc);
    }
    return rc == 0;
}
} // namespace

AudioEngine::AudioEngine(AudioMode mode) : mode_(mode) {}

AudioEngine::~AudioEngine() {
    stop();
}

void AudioEngine::set_mic_callback(MicPacketCb cb) {
    on_mic_packet_ = std::move(cb);
}

bool AudioEngine::start() {
    if (playback_thread_.joinable()) return true;
    stop_.store(false);
    playback_thread_ = std::thread(&AudioEngine::playback_loop, this);
    return true;
}

void AudioEngine::stop() {
    stop_mic();
    stop_.store(true);
    if (playback_thread_.joinable()) playback_thread_.join();
    set_tesla_audio_route(false);
    mixer_.clear_all();
}

void AudioEngine::reassert_route() {
    if (mode_ != AudioMode::Media1) return;
    if (!mixer_.has_active_streams()) return;
    if (!route_enabled_.load(std::memory_order_acquire)) return; // next audio start will enable it
    route_enabled_.store(false, std::memory_order_release);
    set_tesla_audio_route(true);
}

void AudioEngine::on_audio_started(int stream_type, const AudioFormat& fmt) {
    mixer_.stream_started(stream_type, fmt);
}

void AudioEngine::on_audio_payload(int stream_type, const AudioFormat& fmt,
                                   const uint8_t* data, size_t len, int lost) {
    mixer_.push_payload(stream_type, fmt, data, len, lost);
}

void AudioEngine::on_audio_stopped(int stream_type) {
    mixer_.stream_stopped(stream_type);
}

bool AudioEngine::is_media1bridge_running() const {
    std::ifstream f("/service/media1bridge/supervise/stat");
    if (!f) return false;
    std::string st;
    std::getline(f, st);
    return st.find("run") == 0;
}

void AudioEngine::set_tesla_audio_route(bool enable) {
    bool expected = !enable;
    if (!route_enabled_.compare_exchange_strong(expected, enable)) return;

    if (mode_ == AudioMode::Media1) {
        if (enable) {
            if (use_chromium1_.load(std::memory_order_relaxed)) {
                LOGI(kTag, "enabling AudiodService chromium1 cabin");
                if (run_audiod_stream("audio-manager", "enable chromium1 cabin")) return;
                // Newer firmware (2026.26.300.x) exposes the stream as `chromium` (PCM `browser`).
                // Remember the miss so later start/stop cycles do not retry the invalid name.
                use_chromium1_.store(false, std::memory_order_relaxed);
            }
            LOGI(kTag, "enabling AudiodService chromium cabin");
            run_audiod_stream("audio-manager", "enable chromium cabin");
        } else {
            if (use_chromium1_.load(std::memory_order_relaxed)) {
                LOGI(kTag, "disabling AudiodService chromium1");
                if (run_audiod_stream("audio-manager", "disable chromium1")) return;
                use_chromium1_.store(false, std::memory_order_relaxed);
            }
            LOGI(kTag, "disabling AudiodService chromium");
            run_audiod_stream("audio-manager", "disable chromium");
        }
    } else {
        if (enable) {
            LOGI(kTag, "switching media0 to teslabeats cabin");
            run_audiod_stream("master-source-controller", "disable chromium-app");
            run_audiod_stream("audio-manager", "enable teslabeats cabin");
        } else {
            LOGI(kTag, "restoring media0 to chromium-app cabin");
            run_audiod_stream("audio-manager", "disable teslabeats");
            run_audiod_stream("master-source-controller", "enable chromium-app cabin");
        }
    }
}

void AudioEngine::playback_loop() {
    // Prioritize audio writer thread on CPU 0,2,3 to resist UI/dashcam scheduling jitter
    // (isolcpus=1 remains strictly untouched for Tesla audiod)
    if (::setpriority(PRIO_PROCESS, 0, -10) == 0) {
        LOGI(kTag, "playback thread priority boosted (nice=-10)");
    }

    std::string active_dev;
    snd_pcm_t* pcm = nullptr;
    snd_pcm_uframes_t al_buf_frames = 7680;
    snd_pcm_uframes_t al_period_frames = 1920;
    std::vector<int16_t> buf(kPeriodFrames * AudioMixer::kOutChannels);
    uint64_t last_active_ms = 0;
    uint64_t idle_since_ms = 0;
    uint64_t last_bridge_check_ms = 0;
    uint64_t next_wake_ns = 0;
    uint64_t xruns = 0, last_xrun_log_ms = 0;
    bool needs_prefill = true;
    bool bridge_up = (mode_ == AudioMode::Media1) && is_media1bridge_running();

    auto desired_device = [&]() -> std::string {
        if (mode_ == AudioMode::Media0) return "app_out_media";
        // Adaptive routing:
        // - When tesla.carplay (or browser) is open, QtCar runs /service/media1bridge
        //   (media1_loop_in -> media1_out_loop). Write into dmix `app_out_media1` so audio
        //   flows cleanly through media1bridge with zero SPSC collision!
        // - When media1bridge is DOWN (CarPlay minimized), write directly to `media1_out_loop`.
        return bridge_up ? "app_out_media1" : "media1_out_loop";
    };
    // Set after a fallback succeeds (e.g. PipeWire `browser` on 2026.26.300.x); cleared on media1bridge change.
    std::string forced_dev;

    auto close_pcm = [&]() {
        if (pcm) {
            snd_pcm_drop(pcm);
            snd_pcm_close(pcm);
            pcm = nullptr;
            LOGI(kTag, "closed ALSA device %s", active_dev.c_str());
            active_dev.clear();
        }
        needs_prefill = true;
    };

    auto open_pcm = [&](const std::string& dev) -> bool {
        if (pcm && active_dev == dev) return true;
        close_pcm();
        int rc = snd_pcm_open(&pcm, dev.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
        if (rc < 0) {
            LOGW(kTag, "snd_pcm_open(%s) failed: %s", dev.c_str(), snd_strerror(rc));
            pcm = nullptr;
            return false;
        }
        // 160ms ALSA buffer headroom; dmix may negotiate larger slave period (e.g. 6000f/125ms)
        rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                                AudioMixer::kOutChannels, AudioMixer::kOutRate, 1, 160000);
        if (rc < 0) {
            LOGW(kTag, "snd_pcm_set_params(%s) failed: %s", dev.c_str(), snd_strerror(rc));
            snd_pcm_close(pcm);
            pcm = nullptr;
            return false;
        }
        // Override start_threshold to 40ms (2 periods) so ALSA starts immediately after our
        // controlled prefill burst instead of blocking/draining the entire dmix ring buffer!
        snd_pcm_sw_params_t* sw = nullptr;
        snd_pcm_sw_params_alloca(&sw);
        if (snd_pcm_sw_params_current(pcm, sw) == 0) {
            snd_pcm_sw_params_set_start_threshold(pcm, sw, kPeriodFrames * 2);
            snd_pcm_sw_params(pcm, sw);
        }
        al_buf_frames = 7680;
        al_period_frames = 1920;
        snd_pcm_get_params(pcm, &al_buf_frames, &al_period_frames);
        active_dev = dev;
        needs_prefill = true;
        LOGI(kTag, "opened ALSA device %s (48000Hz 2ch S16_LE, buf=%lu period=%lu, media1bridge=%d)",
             active_dev.c_str(),
             static_cast<unsigned long>(al_buf_frames),
             static_cast<unsigned long>(al_period_frames),
             bridge_up ? 1 : 0);
        return true;
    };

    auto write_period = [&]() -> bool {
        bool produced = mixer_.render_s16le(buf.data(), kPeriodFrames);
        if (produced) last_active_ms = now_ms();

        snd_pcm_sframes_t written = snd_pcm_writei(pcm, buf.data(), kPeriodFrames);
        if (written < 0) {
            int err = static_cast<int>(written);
            ++xruns;
            if (now_ms() - last_xrun_log_ms >= 5000) {
                last_xrun_log_ms = now_ms();
                LOGW(kTag, "ALSA %s: playback ran dry (total=%llu)", snd_strerror(err),
                     static_cast<unsigned long long>(xruns));
            }
            written = snd_pcm_recover(pcm, err, 1);
            if (written < 0) {
                LOGW(kTag, "ALSA write error (%s), reopening %s",
                     snd_strerror(static_cast<int>(written)), active_dev.c_str());
                close_pcm();
                ::usleep(50000);
                return false;
            }
            // Retry writing this chunk once after XRUN recovery
            written = snd_pcm_writei(pcm, buf.data(), kPeriodFrames);
            if (written < 0) {
                LOGW(kTag, "ALSA retry write error (%s), reopening %s",
                     snd_strerror(static_cast<int>(written)), active_dev.c_str());
                close_pcm();
                ::usleep(50000);
                return false;
            }
            next_wake_ns = now_ns() + kPeriodNs;
        }
        return true;
    };

    while (!stop_.load()) {
        uint64_t now = now_ms();

        // Monitor /service/media1bridge transitions seamlessly (card open <-> minimized / reverse gear)
        if (mode_ == AudioMode::Media1 && (now - last_bridge_check_ms >= 50)) {
            last_bridge_check_ms = now;
            bool now_up = is_media1bridge_running();
            if (now_up != bridge_up) {
                bridge_up = now_up;
                forced_dev.clear();
                LOGI(kTag, "media1bridge state changed -> %s, switching ALSA target to %s",
                     bridge_up ? "UP" : "DOWN", desired_device().c_str());
                if (pcm) close_pcm();
                if (!bridge_up) {
                    // Wait 80ms so QtCar's `disable chromium` (-200dB) completes first,
                    // then immediately re-enable chromium1 if CarPlay audio is still active!
                    ::usleep(80000);
                    route_enabled_.store(false);
                } else {
                    // QtCar just enabled `chromium` + media1bridge; release our direct `chromium1` gate
                    if (route_enabled_.load()) {
                        set_tesla_audio_route(false);
                    }
                }
            }
        }

        bool has_streams = mixer_.has_active_streams();
        if (!has_streams) {
            if (idle_since_ms == 0) idle_since_ms = now;
            // After 80ms idle (e.g. TEARDOWN when switching to phone speaker), drop/prepare ALSA
            // immediately so stale samples are flushed and the next SETUP starts with a clean prefill.
            if (pcm && !needs_prefill && (now - idle_since_ms >= 80)) {
                snd_pcm_drop(pcm);
                snd_pcm_prepare(pcm);
                needs_prefill = true;
            }
            if (pcm && (now - last_active_ms > 3000)) {
                close_pcm();
                if (!bridge_up || mode_ == AudioMode::Media0) set_tesla_audio_route(false);
                else route_enabled_.store(false);
            }
            ::usleep(10000);
            continue;
        }
        idle_since_ms = 0;

        std::string target = forced_dev.empty() ? desired_device() : forced_dev;
        if (!pcm || active_dev != target) {
            // Only gate chromium1 ourselves when media1bridge is DOWN (when UP, QtCar owns `chromium`)
            if (mode_ == AudioMode::Media0 || !bridge_up) {
                set_tesla_audio_route(true);
            }
            if (!open_pcm(target)) {
                // Newer firmware (PipeWire audio) has no media1 loop PCMs; `browser` is the
                // playback PCM wired to cabin by audiod stream `chromium`.
                if (forced_dev.empty() && target != "browser" && open_pcm("browser")) {
                    LOGI(kTag, "ALSA %s unavailable; using PCM browser", target.c_str());
                    forced_dev = "browser";
                } else {
                    ::usleep(100000);
                    continue;
                }
            }
        }

        if (needs_prefill) {
            // Wait until AudioMixer has accumulated its prime threshold (140ms media / 40ms voice)
            // before writing into ALSA — prevents empty ALSA ring buffer from burst-draining FIFO!
            if (!mixer_.has_primed_audio()) {
                ::usleep(5000);
                continue;
            }
            // Write ONE controlled initial cushion into ALSA without ever draining AudioMixer
            // below ~50ms (especially important right after a media1bridge UP<->DOWN switch!).
            size_t avail_frames = mixer_.max_buffered_frames();
            int prefill_chunks = 1;
            if (avail_frames >= 6240) prefill_chunks = 4;      // >=130ms -> write 80ms, keep >=50ms
            else if (avail_frames >= 3840) prefill_chunks = 2; // >=80ms  -> write 40ms, keep >=40ms
            bool ok = true;
            for (int c = 0; c < prefill_chunks && !stop_.load(); ++c) {
                if (!write_period()) { ok = false; break; }
            }
            if (!ok) continue;
            needs_prefill = false;
            next_wake_ns = now_ns() + kPeriodNs;
            continue;
        }

        // Steady-state monotonic 20ms pacing — never lets dmix's 125ms hw_ptr step burst-drain mixer!
        uint64_t t_now = now_ns();
        if (next_wake_ns > t_now) {
            sleep_until_monotonic_ns(next_wake_ns);
        } else if (t_now - next_wake_ns > 60'000'000ULL) {
            // Resync cleanly after any large scheduling stall rather than burst-catching up
            next_wake_ns = t_now;
        }

        if (!write_period()) continue;

        // Gently lock our monotonic 20ms cadence to ALSA's real hardware consumption rate
        // without ever accelerating into an AudioMixer underrun.
        uint64_t step_ns = kPeriodNs;
        snd_pcm_sframes_t delay = 0;
        if (snd_pcm_delay(pcm, &delay) == 0 &&
            delay >= 0 && delay <= static_cast<snd_pcm_sframes_t>(al_buf_frames) * 2) {
            // Account for tplug (40ms period) and dmix (125ms period) sawtooth floors
            const snd_pcm_sframes_t min_delay = 960; // 20ms floor (below both 40ms tplug & 125ms dmix)
            const snd_pcm_sframes_t max_delay = static_cast<snd_pcm_sframes_t>(al_period_frames) + 5760;
            if (delay > max_delay) {
                step_ns = kPeriodNs + kNudgeNs; // +0.2ms gentle back-off
            } else if (delay < min_delay && mixer_.max_buffered_frames() >= 3840) {
                step_ns = kPeriodNs - kNudgeNs; // -0.2ms catch-up ONLY when mixer has >=80ms surplus
            }
        }
        next_wake_ns += step_ns;
    }

    close_pcm();
    if (!bridge_up || mode_ == AudioMode::Media0) {
        set_tesla_audio_route(false);
    }
}

void AudioEngine::start_mic(const MicUplinkConfig& cfg) {
    stop_mic();
    std::lock_guard<std::mutex> lk(mic_mu_);
    mic_stop_.store(false);
    mic_thread_ = std::thread(&AudioEngine::mic_loop, this, cfg);
}

void AudioEngine::stop_mic() {
    std::lock_guard<std::mutex> lk(mic_mu_);
    mic_stop_.store(true);
    if (mic_thread_.joinable()) mic_thread_.join();
    std::lock_guard<std::mutex> stats(mic_stats_mu_);
    mic_stats_.running = false;
}

AudioEngine::MicReport AudioEngine::mic_report() {
    std::lock_guard<std::mutex> lk(mic_stats_mu_);
    MicReport r = mic_stats_;
    r.ms = mic_since_ ? now_ms() - mic_since_ : 0;
    r.recent_rms = mic_square_n_ ? std::sqrt(mic_square_sum_ / static_cast<double>(mic_square_n_)) : 0;
    mic_stats_.recent_peak = 0;
    mic_square_sum_ = 0;
    mic_square_n_ = 0;
    return r;
}

void AudioEngine::mic_loop(MicUplinkConfig cfg) {
    LOGI(kTag, "opening on-demand mic app_in_voice for %s (%s %dHz, %d ms packets)",
         cfg.audio_type.c_str(),
         cfg.codec == AudioCodecKind::Opus ? "Opus" : "LPCM",
         cfg.sample_rate, cfg.frame_ms);
    {
        std::lock_guard<std::mutex> lk(mic_stats_mu_);
        mic_stats_ = MicReport{};
        mic_stats_.running = true;
        mic_stats_.audio_type = cfg.audio_type;
        mic_since_ = now_ms();
        mic_square_sum_ = 0;
        mic_square_n_ = 0;
    }
    const auto open_failed = [&] {
        std::lock_guard<std::mutex> lk(mic_stats_mu_);
        mic_stats_.failed = true; // stays "running" until the phone is done with it
    };

    snd_pcm_t* cap = nullptr;
    std::string mic_pcm = "app_in_voice";
    bool voice_stream_enabled = false;
    int rc = snd_pcm_open(&cap, mic_pcm.c_str(), SND_PCM_STREAM_CAPTURE, 0);
    if (rc < 0) {
        // Newer firmware (2026.26.300.x / PipeWire): mic capture is `browser_voice`, and
        // audiod must link voice-card -> browser-voice via the `chromium-voice` stream.
        LOGW(kTag, "snd_pcm_open(app_in_voice) failed: %s; trying browser_voice",
             snd_strerror(rc));
        mic_pcm = "browser_voice";
        if (run_audiod_stream("audio-manager", "enable chromium-voice cabin")) {
            voice_stream_enabled = true;
            ::usleep(50000);
        }
        rc = snd_pcm_open(&cap, mic_pcm.c_str(), SND_PCM_STREAM_CAPTURE, 0);
    }
    if (rc < 0) {
        LOGE(kTag, "snd_pcm_open(%s) failed: %s", mic_pcm.c_str(), snd_strerror(rc));
        if (voice_stream_enabled) run_audiod_stream("audio-manager", "disable chromium-voice");
        open_failed();
        return;
    }
    rc = snd_pcm_set_params(cap, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                            1, 48000, 1, 80000);
    if (rc < 0) {
        LOGE(kTag, "snd_pcm_set_params(%s) failed: %s", mic_pcm.c_str(), snd_strerror(rc));
        snd_pcm_close(cap);
        if (voice_stream_enabled) run_audiod_stream("audio-manager", "disable chromium-voice");
        open_failed();
        return;
    }

    OpusEncoder* enc = nullptr;
    if (cfg.codec == AudioCodecKind::Opus) {
        int oerr = 0;
        enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &oerr);
        if (enc && oerr == OPUS_OK) {
            opus_encoder_ctl(enc, OPUS_SET_BITRATE(cfg.opus_bitrate));
        } else {
            LOGW(kTag, "opus_encoder_create failed err=%d", oerr);
            enc = nullptr;
        }
    }

    MicPacketizer packetizer(cfg.key32, static_cast<uint8_t>(cfg.payload_type));
    const size_t cap_frames = static_cast<size_t>(48000 * cfg.frame_ms / 1000);
    std::vector<int16_t> cap_buf(cap_frames);
    uint8_t opus_out[1024];
    // Opus is encoded at 48 kHz; LPCM goes out at the rate the phone asked for (e.g. 16 / 24 kHz).
    const int decim = enc ? 1 : std::max(1, 48000 / std::max(8000, cfg.sample_rate));
    const double gain_db = mic_pcm == "browser_voice" ? kBrowserVoiceGainDb : 0.0;
    MicConditioner conditioner(decim, gain_db);
    LOGI(kTag, "mic %s: gain +%.0f dB, 48000 Hz / %d (levels below are before the gain)", mic_pcm.c_str(), gain_db, decim);

    while (!mic_stop_.load() && !stop_.load()) {
        snd_pcm_sframes_t got = snd_pcm_readi(cap, cap_buf.data(), cap_frames);
        if (got < 0) {
            uint64_t errors = 0;
            {
                std::lock_guard<std::mutex> lk(mic_stats_mu_);
                errors = ++mic_stats_.errors;
            }
            const int rec = snd_pcm_recover(cap, static_cast<int>(got), 1);
            if (errors <= 3 || rec < 0) {
                if (errors <= 10 || errors % 500 == 0) {
                    LOGW(kTag, "microphone read error %llu: %s (recover: %s)", static_cast<unsigned long long>(errors),
                         snd_strerror(static_cast<int>(got)), rec < 0 ? snd_strerror(rec) : "ok");
                }
                if (rec < 0) ::usleep(20000);
            }
            continue;
        }
        {
            int peak = 0;
            double sum = 0;
            for (snd_pcm_sframes_t i = 0; i < got; ++i) {
                const int v = cap_buf[static_cast<size_t>(i)];
                peak = std::max(peak, std::abs(v));
                sum += static_cast<double>(v) * v;
            }
            std::lock_guard<std::mutex> lk(mic_stats_mu_);
            if (mic_stats_.frames == 0) {
                LOGI(kTag, "first sound from the microphone after %llu ms",
                     static_cast<unsigned long long>(now_ms() - mic_since_));
            }
            mic_stats_.frames += static_cast<uint64_t>(got);
            mic_stats_.peak = std::max(mic_stats_.peak, peak);
            mic_stats_.recent_peak = std::max(mic_stats_.recent_peak, peak);
            if (got == static_cast<snd_pcm_sframes_t>(cap_frames)) ++mic_stats_.packets;
            mic_square_sum_ += sum;
            mic_square_n_ += static_cast<uint64_t>(got);
        }
        if (got != static_cast<snd_pcm_sframes_t>(cap_frames)) continue;

        const std::vector<int16_t>& pcm = conditioner.process(cap_buf.data(), cap_frames);
        if (cfg.codec == AudioCodecKind::Opus && enc) {
            int nbytes = opus_encode(enc, pcm.data(), static_cast<int>(cap_frames),
                                     opus_out, sizeof(opus_out));
            if (nbytes > 0 && on_mic_packet_) {
                uint32_t rtp_samples = static_cast<uint32_t>(cfg.clock_rate * cfg.frame_ms / 1000);
                on_mic_packet_(cfg.peer, packetizer.seal(opus_out, static_cast<size_t>(nbytes), rtp_samples));
            }
        } else {
            Bytes be = MicPacketizer::swap_pcm_le_to_be(pcm.data(), pcm.size());
            if (on_mic_packet_) {
                on_mic_packet_(cfg.peer, packetizer.seal(be.data(), be.size(), static_cast<uint32_t>(pcm.size())));
            }
        }
    }

    if (voice_stream_enabled) run_audiod_stream("audio-manager", "disable chromium-voice");
    if (enc) opus_encoder_destroy(enc);
    snd_pcm_drop(cap);
    snd_pcm_close(cap);
    std::lock_guard<std::mutex> lk(mic_stats_mu_);
    LOGI(kTag, "closed on-demand mic %s: %llu ms, %llu frames, %llu packets, %llu read errors, peak %d of 32768",
         mic_pcm.c_str(),
         static_cast<unsigned long long>(now_ms() - mic_since_), static_cast<unsigned long long>(mic_stats_.frames),
         static_cast<unsigned long long>(mic_stats_.packets), static_cast<unsigned long long>(mic_stats_.errors),
         mic_stats_.peak);
}

} // namespace carplay
