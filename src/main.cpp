#include "airplay/airplay_session.h"
#include "airplay/hap_crypto.h"
#include "app/link_arbiter.h"
#include "app/phone_link.h"
#include "app/session_hub.h"
#include "app/wireless_link.h"
#include "apple/lockdown.h"
#include "apple/mfi_auth.h"
#include "audio/audio_engine.h"
#include "common/display_layout.h"
#include "common/log.h"
#include "config/phone_book.h"
#include "config/settings.h"
#include "input/touch_input.h"
#include "input/touch_router.h"
#include "net/lwip_stack.h"
#include "oem_icon.h" // generated from assets/icon_settings.png
#include "app/call_recovery.h"
#include "tesla/factory_bluetooth.h"
#include "tesla/media_panel.h"
#include "tesla/vehicle_state.h"
#include "ui/app_ui.h"
#include "usb/qt_mirror_client.h"
#include "usb/usb_host.h"
#include "video/egl_renderer.h"
#include "video/vaapi_decoder.h"

#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {

constexpr const char* kTag = "main";
std::atomic<bool> g_stop{false};

void on_signal(int sig) {
    (void)sig;
    g_stop.store(true);
}

bool replace_json_bool(std::string& text, const char* key, bool value) {
    const std::string quoted = std::string("\"") + key + "\"";
    const size_t pos = text.find(quoted);
    if (pos == std::string::npos) return false;
    const size_t colon = text.find(':', pos + quoted.size());
    if (colon == std::string::npos) return false;
    const size_t at = text.find_first_not_of(" \t\r\n", colon + 1);
    if (at == std::string::npos) return false;
    if (text.compare(at, 4, "true") == 0) {
        text.replace(at, 4, value ? "true" : "false");
        return true;
    }
    if (text.compare(at, 5, "false") == 0) {
        text.replace(at, 5, value ? "true" : "false");
        return true;
    }
    return false;
}

// Keep Tesla's default-open mode in sync with the saved user preference, so launching
// CarPlay never flashes fullscreen -> card (or card -> fullscreen) before settling.
void set_webapp_default_maximized(const std::string& path, bool fullscreen) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    if (!replace_json_bool(text, "appWindowDefaultOpensToMaximized", fullscreen)) return;
    const std::string tmp = path + ".layout.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out) {
            out.close();
            ::unlink(tmp.c_str());
            return;
        }
    }
    ::chmod(tmp.c_str(), 0644);
    if (::rename(tmp.c_str(), path.c_str()) != 0) ::unlink(tmp.c_str());
}

void print_usage(const char* argv0) {
    std::fprintf(stderr,
        "Tesla MCU2 Native CarPlay Daemon (carplayd): cable, optionally also wireless\n"
        "Usage: %s [options]\n"
        "  --mfi-dir DIR       Directory with certificate.p7b & identity.pk8 (default: /run/thirdparty/carplay/mfi)\n"
        "  --state-dir DIR     Persistent state/pairings dir (default: /home/thirdparty/carplay/state)\n"
        "  --geom-file PATH    QtCar i2v geometry file (default: /opt/games/run/i2v/chromium.touch-WebApp.tesla.carplay-cid.geometry)\n"
        "  --shell-sock PATH   carplay-shell control socket for direct composite (default: /run/thirdparty/carplay/shell.sock)\n"
        "  --overlay-window    Use legacy floating TeslaTest overlay instead of direct WebApp.tesla.carplay composite\n"
        "  --touch-dev PATH    Touch evdev node (default: /dev/input/event1)\n"
        "  --audio-mode MODE   media1 (default) or media0\n"
        "  --font PATH         UI font with Chinese glyphs (default: search the system fonts)\n"
        "  --hevc              Start with H.265 regardless of the saved setting\n"
        "  --no-hevc           Start with H.264 regardless of the saved setting\n"
        "  --no-mic            Disable microphone uplink\n"
        "  --no-media-panel    Disable ChromiumAdapter media panel sync\n"
        "  --wireless          Start with wireless as the fallback for the cable, regardless of the saved setting\n"
        "  --no-wireless       Start with the cable only, regardless of the saved setting\n"
        "  --bt-mac MAC        Only ever connect this phone wirelessly (default: any paired one)\n"
        "  --bt-overlay PATH   bsa-dg-overlay.sh, applied before Bluetooth is first used (default: none)\n"
        "  --headless          Run without X11/EGL/touch (protocol/audio bench mode)\n"
        "  --debug             Enable verbose logging\n"
        "  --quiet             Log warnings and errors only\n",
        argv0);
}

} // namespace

int main(int argc, char** argv) {
    using namespace carplay;

    std::string mfi_dir = "/run/thirdparty/carplay/mfi";
    std::string state_dir = "/home/thirdparty/carplay/state";
    std::string geom_file = "/opt/games/run/i2v/chromium.touch-WebApp.tesla.carplay-cid.geometry";
    std::string shell_sock = "/run/thirdparty/carplay/shell.sock";
    std::string touch_dev = "/dev/input/event1";
    AudioMode audio_mode = AudioMode::Media1;
    std::string font_path;
    int hevc_override = -1; // -1 = use the saved setting
    bool use_mic = true;
    bool use_media_panel = true;
    bool headless = false;
    int wireless_override = -1; // -1 = use the saved setting
    std::string wireless_bt_mac;
    std::string bt_overlay_script;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--mfi-dir" && i + 1 < argc) mfi_dir = argv[++i];
        else if (arg == "--state-dir" && i + 1 < argc) state_dir = argv[++i];
        else if (arg == "--geom-file" && i + 1 < argc) geom_file = argv[++i];
        else if (arg == "--shell-sock" && i + 1 < argc) shell_sock = argv[++i];
        else if (arg == "--overlay-window") shell_sock.clear();
        else if (arg == "--touch-dev" && i + 1 < argc) touch_dev = argv[++i];
        else if (arg == "--audio-mode" && i + 1 < argc) {
            std::string m = argv[++i];
            if (m == "media0") audio_mode = AudioMode::Media0;
            else if (m == "media1") audio_mode = AudioMode::Media1;
            else { print_usage(argv[0]); return 2; }
        } else if (arg == "--font" && i + 1 < argc) font_path = argv[++i];
        else if (arg == "--hevc") hevc_override = 1;
        else if (arg == "--no-hevc") hevc_override = 0;
        else if (arg == "--no-mic") use_mic = false;
        else if (arg == "--no-media-panel") use_media_panel = false;
        else if (arg == "--wireless") wireless_override = 1;
        else if (arg == "--no-wireless") wireless_override = 0;
        else if (arg == "--bt-overlay" && i + 1 < argc) bt_overlay_script = argv[++i];
        else if (arg == "--bt-mac" && i + 1 < argc) wireless_bt_mac = argv[++i];
        else if (arg == "--headless") headless = true;
        else if (arg == "--debug") set_log_level(LogLevel::Debug);
        else if (arg == "--quiet") set_log_level(LogLevel::Warn);
        else if (arg == "--help" || arg == "-h") { print_usage(argv[0]); return 0; }
        else { print_usage(argv[0]); return 2; }
    }

    set_log_limit(4 * 1024 * 1024);
    std::signal(SIGPIPE, SIG_IGN);
    // Reset any inherited low priority (e.g. nice=+10 from sshd) so worker threads start at NI=0
    ::setpriority(PRIO_PROCESS, 0, 0);
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    ::mkdir(state_dir.c_str(), 0700);
    std::string pairings_dir = state_dir + "/pairings";
    ::mkdir(pairings_dir.c_str(), 0700);

    const std::string settings_path = state_dir + "/settings.properties";
    std::mutex settings_mu;
    Settings settings = load_settings(settings_path);
    // Card layout only. Fullscreen is not usable on 2026.26.300: QtCar powers the drive rail
    // off ("App wants to Maximize while vehicle is parked") both for an app-initiated
    // maximizeAppWindow request and for a manifest that opens the window maximized.
    settings.fullscreen = false;
    if (hevc_override >= 0) settings.hevc = hevc_override == 1;
    if (wireless_override >= 0) {
        settings.connection = wireless_override == 1 ? ConnectionMode::PreferWired : ConnectionMode::WiredOnly;
    }
    PhoneBook phone_book(state_dir);
    std::mutex layout_mu;
    VehicleStateMonitor vehicle_state;

    // Ask Tesla's window manager to show CarPlay as a maximized window or a right-side card.
    // The waiting-page settings may be changed before the app window exists, so callers retry
    // through the renderer's visible callback once CarPlay is actually on screen.
    //
    // 2026.26.300 QtCar treats an app-initiated maximize request while the vehicle is parked
    // ("App wants to Maximize while vehicle is parked") as a request to power the drive rail
    // off, which drops the car back to P in a loop. So never send a maximize request from
    // the running app: fullscreen comes only from the webapp manifest's
    // appWindowDefaultOpensToMaximized when QtCar opens the app window from the launcher.
    // Collapsing back to the card (boolean:false) is safe and still allowed.
    auto apply_window_layout = [&](bool fullscreen) {
        std::lock_guard<std::mutex> lk(layout_mu);
        if (fullscreen) {
            LOGI(kTag, "display mode: fullscreen is manifest-default only (skipping dbus maximize request)");
            return;
        }
        const std::string cmd =
            std::string("timeout 3 /usr/bin/dbus-send --system --type=method_call --print-reply --reply-timeout=2000 "
                        "--dest=com.tesla.CenterDisplayDbus /CenterDisplayDbus "
                        "com.tesla.CenterDisplayDbus.maximizeAppWindow string:CarPlay boolean:false") +
            " >/dev/null 2>&1";
        const int rc = std::system(cmd.c_str());
        LOGI(kTag, "display mode request: fullscreen=0 (dbus rc=%d)", rc);
    };

    // Keep the app manifest's default-open mode in sync with the saved layout, both in the
    // persistent package and in the currently mounted runtime copy.
    const size_t state_slash = state_dir.find_last_of('/');
    const std::string app_base = state_slash == std::string::npos ? std::string(".") : state_dir.substr(0, state_slash);
    auto sync_webapp_layout_default = [&](bool fullscreen) {
        set_webapp_default_maximized(app_base + "/webapp/tesla.carplay/webapp.json", fullscreen);
        set_webapp_default_maximized("/run/thirdparty/carplay/web-apps/tesla.carplay/webapp.json", fullscreen);
        // Runtime copy may live in an overlay-backed web-apps directory instead of the bind-mount stage.
        set_webapp_default_maximized("/usr/tesla/UI/assets/web-apps/tesla.carplay/webapp.json", fullscreen);
    };
    auto localized = [&](const char* zh, const char* english) {
        std::lock_guard<std::mutex> lk(settings_mu);
        return std::string(settings.english ? english : zh);
    };
    sync_webapp_layout_default(settings.fullscreen);

    LOGI(kTag, "carplayd " CARPLAY_VERSION);
    LOGI(kTag, "Starting carplayd (audio=%s wireless=%d size=%d fps=%d hevc=%d fullscreen=%d bg_render=%d media_panel=%d mic=%d panel=%d headless=%d)",
         audio_mode == AudioMode::Media1 ? "media1" : "media0",
         settings.connection == ConnectionMode::PreferWired ? 1 : 0,
         settings.size_level, settings.fps, settings.hevc ? 1 : 0,
         settings.fullscreen ? 1 : 0, settings.bg_render ? 1 : 0, settings.media_panel ? 1 : 0,
         use_mic ? 1 : 0, use_media_panel ? 1 : 0, headless ? 1 : 0);

    // 1. Load Offline MFi 3.0 credentials
    MfiAuth mfi;
    if (!mfi.load(mfi_dir + "/certificate.p7b", mfi_dir + "/identity.pk8")) {
        LOGE(kTag, "No usable MFi credentials (certificate.p7b + identity.pk8) in %s; see README", mfi_dir.c_str());
        return 1;
    }

    // 2. Load/create persistent AirPlay HAP Ed25519 identity
    AirPlayPairingStore hap_store;
    if (!hap_store.load_or_create(state_dir + "/airplay_identity.properties")) {
        LOGE(kTag, "Failed to initialize AirPlay identity store");
        return 1;
    }

    // Written on the USB thread, read by others: the phone that is plugged in now.
    std::mutex phone_mu;
    std::string cable_phone_id;
    std::string cable_bt_address; // of a phone that was turned away, see PhoneLink::Params::admit
    const FactoryBluetooth factory_bt;
    // What the last connection over each link was made with: its server is set up on one thread and
    // reports its session on another.
    std::atomic<int> wired_fps{60}, wireless_fps{60};
    std::atomic<bool> in_call{false}; // over CarPlay
    CallRecovery call_recovery;

    UsbHost usb;
    QtMirrorClient qt_mirror;
    std::atomic<bool> want_mirror_mode{false};
    std::atomic<bool> mirror_active{false};
    std::atomic<bool> mirror_auto_exit_alert{false};
    std::atomic<bool> mirror_audio_started{false};
    AudioFormat mirror_audio_fmt;
    mirror_audio_fmt.codec = AudioCodecKind::Lpcm;
    mirror_audio_fmt.sample_rate = 48000;
    mirror_audio_fmt.channels = 2;
    mirror_audio_fmt.stream_type = 100;
    mirror_audio_fmt.audio_type = "media";
    mirror_audio_fmt.lpcm_le = true;
    std::mutex mirror_audio_mu;
    LinkArbiter arbiter;
    arbiter.set_wireless_enabled(settings.connection == ConnectionMode::PreferWired);
    std::unique_ptr<WirelessLink> wireless; // created below, lives until the end
    std::atomic<LinkKind> session_link{LinkKind::None};

    // 3. UI (waiting page + settings drawer) + Video Decoder + EGL Renderer + Passive Touch
    std::unique_ptr<AppUi> ui;
    VaapiDecoder decoder;
    std::unique_ptr<EglRenderer> renderer;
    std::unique_ptr<TouchRouter> touch_router;
    std::unique_ptr<TouchInput> touch;
    // Frames still in the decoder when a session ends must not bring the old picture back.
    std::atomic<bool> video_live{false};
    auto show_frame = [&](std::shared_ptr<DecodedVideoFrame> frame) {
        if (frame) frame->aspect_fit = mirror_active.load(std::memory_order_acquire);
        if (video_live.load()) renderer->push_frame(std::move(frame));
    };

    auto refresh_phones = [&]() {
        if (!ui) return;
        std::vector<PairedPhone> phones = phone_book.list(wireless ? wireless->phones() : std::vector<PairedPhone>());
        const std::string wireless_id = wireless ? wireless->current_phone_id() : std::string();
        std::lock_guard<std::mutex> lk(phone_mu);
        ui->set_phones(std::move(phones), cable_phone_id, wireless_id);
    };

    std::unique_ptr<MediaPanelBridge> media_panel;
    if (use_media_panel) {
        media_panel = std::make_unique<MediaPanelBridge>(18777, 9001);
        media_panel->set_enabled(settings.media_panel);
        media_panel->set_cell_only_query([] { return VehicleStateMonitor::query_cell_only(); });
        media_panel->start();
    }

    if (!headless) {
        UiActions actions;
        actions.apply = [&](const Settings& s) {
            if (!save_settings(settings_path, s)) return ApplyResult::Failed;
            bool need_reconnect = false;
            bool layout_changed = false;
            {
                std::lock_guard<std::mutex> lk(settings_mu);
                need_reconnect = s.needs_reconnect(settings);
                layout_changed = s.fullscreen != settings.fullscreen;
                settings = s;
            }
            if (renderer) renderer->set_bg_render(s.bg_render);
            if (media_panel) media_panel->set_enabled(s.media_panel);
            arbiter.set_wireless_enabled(s.connection == ConnectionMode::PreferWired);
            if (layout_changed) {
                if (!s.fullscreen) {
                    const bool currently_maximized =
                        renderer && renderer->live_state().active_view_area == kViewAreaMaximized;
                    if (currently_maximized) apply_window_layout(false);
                } else {
                    LOGI(kTag, "fullscreen preference saved to webapp manifest; reopen the CarPlay app to apply");
                }
                sync_webapp_layout_default(s.fullscreen);
            }
            LOGI(kTag, "settings saved: wireless=%d size=%d fps=%d hevc=%d fullscreen=%d bg_render=%d media_panel=%d (reconnect=%d layout_changed=%d)",
                 s.connection == ConnectionMode::PreferWired ? 1 : 0,
                 s.size_level, s.fps, s.hevc ? 1 : 0, s.fullscreen ? 1 : 0,
                 s.bg_render ? 1 : 0, s.media_panel ? 1 : 0,
                 need_reconnect ? 1 : 0, layout_changed ? 1 : 0);
            if (!need_reconnect) return ApplyResult::Applied;
            // /info is only read at session start.
            if (!wireless->current_phone_id().empty()) {
                wireless->restart_session();
                if (session_link.load() == LinkKind::Wireless) {
                    return s.connection == ConnectionMode::PreferWired ? ApplyResult::Restarting : ApplyResult::Saved;
                }
            }
            if (!usb.is_connected()) return ApplyResult::Saved;
            arbiter.cable_restarting(now_ms());
            usb.request_restart();
            return ApplyResult::Restarting;
        };
        actions.forget_phone = [&](const std::string& wired_id, const std::string& wireless_id) {
            bool wired = !wired_id.empty();
            {
                std::lock_guard<std::mutex> lk(phone_mu);
                if (wired_id == cable_phone_id) wired = false; // plugged in meanwhile
            }
            if (wired) phone_book.forget(wired_id);
            if (!wireless_id.empty() && wireless_id != wireless->current_phone_id()) {
                wireless->forget(wireless_id);
                phone_book.forget(wireless_id);
            }
            refresh_phones();
        };
        actions.pair_wireless = [&](bool on) { wireless->set_pairing(on); };
        actions.connect_wireless = [&] { wireless->connect_now(); };
        actions.switch_wifi_on = [&] { wireless->switch_wifi_on(); };
        actions.set_usb_mirror = [&](bool on) {
            if (on) {
                if (vehicle_state.parked_state() == 0) {
                    if (ui) ui->show_alert(localized("请先挂入 P 挡再开启有线屏幕镜像",
                                                     "Shift into Park before starting wired screen mirroring"));
                    return;
                }
                want_mirror_mode.store(true, std::memory_order_release);
            } else {
                want_mirror_mode.store(false, std::memory_order_release);
            }
        };
        ui = std::make_unique<AppUi>(font_path, std::move(actions));
        ui->set_saved_settings(settings);

        renderer = std::make_unique<EglRenderer>(geom_file, *ui, shell_sock);
        renderer->set_bg_render(settings.bg_render);
        decoder.set_callbacks(show_frame, nullptr);
        decoder.start();
        renderer->start();
    }

    // 4. Audio Engine (media1 or media0 output + on-demand mic)
    AudioEngine audio(audio_mode);
    audio.start();

    // 6. USB Host + Userspace lwIP IPv6 (fe80::2) + AirPlay2 Server
    LwipStack lwip;
    lwip.set_io(
        [&](const uint8_t* frame, size_t len) { return usb.send_ncm_frame(frame, len); },
        [&]() { usb.wake(); });

    AirPlayServerConfig ap_cfg;
    ap_cfg.microphone = use_mic;
    if (!headless) {
        ap_cfg.oem_icon_label = localized("投屏设置", "CarPlay Settings");
        ap_cfg.oem_icon_png.assign(kOemIconPng, kOemIconPng + sizeof(kOemIconPng));
    }

    // The app's side of a CarPlay session, whichever link it runs over (see SessionHub).
    SessionHub* hub_ptr = nullptr;
    AirPlayCallbacks ap_cbs;
    ap_cbs.on_session_state = [&](bool active, const SessionPhone& phone) {
        const LinkKind link = hub_ptr->active_link();
        const bool on_air = link == LinkKind::Wireless;
        LOGI(kTag, "%s CarPlay session %s", on_air ? "Wireless" : "Wired", active ? "ACTIVE" : "ENDED");
        session_link.store(active ? link : LinkKind::None);
        if (!on_air) arbiter.cable_session(active, now_ms());
        if (active) {
            std::string id;
            if (on_air) {
                id = wireless->current_phone_id();
            } else {
                std::lock_guard<std::mutex> lk(phone_mu);
                id = cable_phone_id;
            }
            phone_book.remember(id, phone.name, phone.controller_id, phone.device_id);
            const int night = vehicle_state.night_state();
            if (night >= 0) hub_ptr->send_night_mode(night == 1);
        }
        if (ui) {
            ui->set_session(active, phone.name, on_air ? wireless_fps.load() : wired_fps.load(), link);
            if (!active && !on_air) ui->set_phase(usb.is_connected() ? LinkPhase::Connecting : LinkPhase::WaitingUsb);
            refresh_phones();
        }
        if (!active) {
            call_recovery.on_session_end();
            video_live.store(false);
            if (renderer) renderer->clear_video();
            decoder.reset();
            if (media_panel) media_panel->clear();
        }
    };
    ap_cbs.on_video_config = [&](VideoCodec codec, const Bytes& extra) {
        if (headless) return;
        video_live.store(true);
        ui->set_video_info(codec == VideoCodec::H265 ? "H.265" : "H.264");
        decoder.push_config(codec, extra);
    };
    ap_cbs.on_video_frame = [&](const Bytes& nalus) {
        if (!headless) decoder.push_packet(nalus);
    };
    ap_cbs.on_audio_started = [&](int stype, const AudioFormat& fmt) {
        audio.on_audio_started(stype, fmt);
        call_recovery.on_stream_started(stype, (stype == 100 || stype == 102) && fmt.audio_type == "media");
        if (stype == 100) in_call.store(fmt.audio_type == "telephony");
        if (ui && stype == 100) ui->set_in_call(in_call.load());
        if (media_panel && (stype == 100 || stype == 102) && fmt.audio_type == "media") {
            media_panel->on_media_audio_started();
        }
    };
    ap_cbs.on_audio_payload = [&](int stype, const AudioFormat& fmt, const uint8_t* data, size_t len, int lost) {
        audio.on_audio_payload(stype, fmt, data, len, lost);
    };
    ap_cbs.on_audio_stopped = [&](int stype) {
        audio.on_audio_stopped(stype);
        call_recovery.on_stream_stopped(stype);
        if (stype == 100) in_call.store(false);
        if (ui && stype == 100) ui->set_in_call(false);
    };
    ap_cbs.on_mic_started = [&](const MicUplinkConfig& cfg) {
        audio.start_mic(cfg);
    };
    ap_cbs.on_mic_stopped = [&]() {
        audio.stop_mic();
    };

    ap_cbs.on_host_ui = [&]() {
        if (!ui) return;
        LOGI(kTag, "settings opened from the CarPlay home screen");
        ui->open_panel();
        touch_router->ui_opened();
    };

    SessionHub hub(std::move(ap_cbs));
    hub_ptr = &hub;
    AirPlayServer airplay(lwip, mfi, hap_store, ap_cfg, hub.callbacks_for(LinkKind::Wired));
    hub.attach(LinkKind::Wired, &airplay);

    // Wire cross-module callbacks
    audio.set_mic_callback([&](const Ip6Endpoint& dst, Bytes pkt) { hub.send_mic_packet(dst, std::move(pkt)); });
    if (media_panel) media_panel->set_callback([&](HidMediaKey key) { hub.send_media_key(key); });

    // Wireless CarPlay, on its own thread; does nothing while the setting is off or the cable is in use.
    {
        WirelessLink::Params wp;
        wp.state_dir = state_dir;
        wp.bt_mac = wireless_bt_mac;
        wp.bt_overlay_script = bt_overlay_script;
        wp.factory = &factory_bt;
        WirelessLink::Hooks wh;
        wh.permit = [&]() { return arbiter.wireless(now_ms()); };
        wh.display = [&]() {
            std::lock_guard<std::mutex> lk(settings_mu);
            wireless_fps.store(settings.fps);
            return WirelessLink::Display{display_size_mm(settings.size_level), settings.fps, settings.hevc};
        };
        wh.session = hub.callbacks_for(LinkKind::Wireless);
        wh.on_server = [&](AirPlayServer* server) {
            hub.attach(LinkKind::Wireless, server);
            // A session starts in the card layout; a window that is already maximized must say so.
            if (!server || !renderer) return;
            const int area = renderer->live_state().active_view_area;
            if (area != ap_cfg.initial_view_area) server->send_view_area(area);
        };
        wh.on_status = [&](const WirelessStatus& st) {
            if (!ui) return;
            if (st.issue == WirelessIssue::FactoryPairing) ui->set_car_name(factory_bt.own_name());
            ui->set_wireless(st);
            refresh_phones();
        };
        wh.on_pairing_done = [&](bool added) {
            refresh_phones();
            if (ui) {
                ui->show_notice(added ? localized("手机已添加，正在连接", "iPhone added. Connecting…")
                                      : localized("没有手机完成配对，可以再试一次", "No iPhone completed pairing. Try again."));
            }
        };
        wh.in_call = [&] { return in_call.load(); };
        wh.on_back_to_5ghz = [&] {
            if (ui) ui->show_alert(localized("2.4G Wi-Fi 已断开，正在把 CarPlay 切回 5G，稍等几秒",
                                             "2.4 GHz Wi-Fi disconnected. Switching CarPlay back to 5 GHz…"));
        };
        wh.on_wifi_stays_off = [&] { if (ui) ui->wifi_stays_off(); };
        wh.on_no_answer = [&] { if (ui) ui->call_unanswered(); };
        wh.on_slow_wifi = [&](int time) { if (ui) ui->set_slow_wifi(time); };
        wh.on_unblocked = [&](const std::string& id) {
            phone_book.forget(id);
            refresh_phones();
            if (ui) ui->show_notice(localized("已从车机蓝牙移除，现在可以重新添加无线手机",
                                              "Removed from the car's Bluetooth. You can now re-add the wireless iPhone."));
        };
        // A phone that is only being charged may play music as well.
        wh.on_now_playing = [&](const NowPlayingInfo& np) {
            if (media_panel && session_link.load() == LinkKind::Wireless) media_panel->update_now_playing(np);
        };
        wh.on_artwork = [&](const Bytes& jpg) {
            if (media_panel && session_link.load() == LinkKind::Wireless) media_panel->update_artwork(jpg);
        };
        wireless = std::make_unique<WirelessLink>(mfi, hap_store, ap_cfg, std::move(wp), std::move(wh));
    }
    refresh_phones();

    if (!headless && renderer) {
        decoder.set_callbacks(
            show_frame,
            [&]() { hub.send_force_keyframe(); });
        renderer->set_callbacks(
            [&](int area_idx) { hub.send_view_area(area_idx); },
            [&](bool visible) {
                if (visible) {
                    bool want_card = false;
                    if (mirror_active.load(std::memory_order_acquire)) {
                        want_card = false; // mirror mode keeps its own window layout
                    } else {
                        std::lock_guard<std::mutex> lk(settings_mu);
                        want_card = !settings.fullscreen;
                    }
                    const bool currently_maximized =
                        renderer->live_state().active_view_area == kViewAreaMaximized;
                    // Only ever collapse to the card. Never ask QtCar to maximize from the
                    // running app: 2026.26.300 treats that as "App wants to Maximize while
                    // vehicle is parked" and powers the drive rail off. Fullscreen comes only
                    // from the manifest default when the app is opened from the launcher.
                    if (want_card && currently_maximized) apply_window_layout(false);
                }
                if (visible) audio.reassert_route();
                if (visible && session_link.load() != LinkKind::None) hub.send_force_keyframe();
                if (visible && !mirror_active.load(std::memory_order_acquire)) wireless->call_now();
                if (!visible) ui->close_panel();
            });
        touch_router = std::make_unique<TouchRouter>(
            [&]() { return ui->wants_touch(); },
            [&](const std::vector<HidTouchContact>& contacts) { hub.send_touch(contacts); },
            [&](const std::vector<HidTouchContact>& contacts) { ui->on_touch(contacts); },
            [&](const HidTouchContact& c) { return ui->on_note(c); });
        touch = std::make_unique<TouchInput>(touch_dev, *renderer,
            [&](const std::vector<HidTouchContact>& contacts) { touch_router->route(contacts); });
        touch->start();
    }

    // 7. Apple USBMUX + Lockdown + iAP2 control session (per USB attachment)
    PhoneLink phone_link(mfi, [&](const uint8_t* data, size_t len) {
        return usb.send_mux_packet(data, len);
    });
    phone_link.set_callbacks(
        [&](LinkPhase p) {
            arbiter.cable_phase(p, now_ms());
            if (ui) ui->set_phase(p);
        },
        [&](const NowPlayingInfo& np) {
            call_recovery.on_playing(np.playback_status == 1);
            if (media_panel && session_link.load() != LinkKind::Wireless) media_panel->update_now_playing(np);
        },
        [&](const Bytes& jpg) {
            if (media_panel && session_link.load() != LinkKind::Wireless) media_panel->update_artwork(jpg);
        });

    usb.set_callbacks(
        // on_ready (runs on USB/lwIP thread)
        [&](const UsbDeviceInfo& info) {
            phone_link.stop();
            arbiter.cable_attached(now_ms()); // from here on a wireless session winds up

            lwip.bring_up(info.ncm_mac);
            airplay.update_device_id(info.ncm_mac_str);
            const std::string car_bt = factory_bt.own_address();
            airplay.update_bluetooth_id(car_bt);
            LOGI(kTag, "phone on the cable; it is told the car's Bluetooth address %s", mask_bt_address(car_bt).c_str());
            Settings now_settings;
            {
                std::lock_guard<std::mutex> lk(settings_mu);
                now_settings = settings;
            }
            wired_fps.store(now_settings.fps);
            airplay.configure_display(display_size_mm(now_settings.size_level), now_settings.fps, now_settings.hevc);
            airplay.start_listening();
            // A session starts in the card layout; a window that is already maximized must say so.
            if (renderer) {
                const int area = renderer->live_state().active_view_area;
                if (area != ap_cfg.initial_view_area) airplay.send_view_area(area);
            }
            if (ui) {
                {
                    std::lock_guard<std::mutex> lk(phone_mu);
                    cable_phone_id = lockdown_phone_id(info.serial);
                }
                refresh_phones();
                ui->set_phase(LinkPhase::Connecting);
            }

            PhoneLink::Params params;
            params.pairings_dir = pairings_dir;
            params.ipv6_address = lwip.local_ipv6();
            params.airplay_port = ap_cfg.port;
            params.airplay_pubkey_hex = hap_store.identity().public_key_hex();
            params.airplay_source_version = ap_cfg.source_version;
            params.carplay_active = [&]() { return airplay.is_session_active(); };
            // A phone still in a wireless session may ignore the cable's invitation.
            params.before_start = [&]() {
                if (!wireless->wait_closed(5000)) LOGW(kTag, "the wireless session is still not closed");
            };
            // A phone that is also paired with the car's own Bluetooth may put its calls there: no CarPlay
            // until that pairing is gone. If either address cannot be read, CarPlay goes ahead.
            params.admit = [&, id = lockdown_phone_id(info.serial)](const std::string& told) {
                std::string address = normalize_bt_address(told);
                const bool from_phone = !address.empty();
                if (!from_phone) address = phone_book.bluetooth_address(id);
                const auto listed = factory_bt.paired(address);
                LOGI(kTag, "phone on the cable: Bluetooth address %s (%s), in the car's own Bluetooth list: %s",
                     mask_bt_address(address).c_str(),
                     from_phone ? "from the phone" : address.empty() ? "not known" : "from an earlier session",
                     listed_text(listed));
                if (listed != FactoryBluetooth::Listed::Yes) return true;
                std::string name;
                for (const auto& p : factory_bt.phones()) if (p.address == address) name = p.name;
                {
                    std::lock_guard<std::mutex> lk(phone_mu);
                    cable_bt_address = address;
                }
                if (ui) {
                    ui->set_car_name(factory_bt.own_name());
                    ui->set_blocked_phone(name);
                }
                LOGW(kTag, "CarPlay is held back until that phone is removed from the car's own Bluetooth");
                return false;
            };
            const auto blocked_address = [&]() {
                std::lock_guard<std::mutex> lk(phone_mu);
                return cable_bt_address;
            };
            params.still_blocked = [&, blocked_address]() {
                return factory_bt.paired(blocked_address()) != FactoryBluetooth::Listed::No;
            };
            // The user was told to remove the car on the phone too, and with it our wireless pairing.
            params.on_unblocked = [&, blocked_address]() {
                const std::string air = kWirelessIdPrefix + blocked_address();
                wireless->forget(air);
                phone_book.forget(air);
                refresh_phones();
            };
            phone_link.start(info, std::move(params));
        },
        // on_disconnect (runs on USB/lwIP thread)
        [&](const std::string& reason) {
            LOGI(kTag, "USB disconnected (%s); tearing down AirPlay + lwIP + iAP2", reason.c_str());
            airplay.stop_listening();
            lwip.bring_down();
            phone_link.cancel();
            arbiter.cable_detached(now_ms());
            if (ui) {
                {
                    std::lock_guard<std::mutex> lk(phone_mu);
                    cable_phone_id.clear();
                }
                refresh_phones();
                ui->set_phase(LinkPhase::WaitingUsb);
            }
            // Not when it was only charging next to a wireless session: that one goes on.
            if (session_link.load() != LinkKind::Wireless) {
                if (media_panel) media_panel->clear();
                video_live.store(false);
                if (renderer) renderer->clear_video();
            }
        },
        // on_ncm_rx (runs on USB/lwIP thread)
        [&](const uint8_t* frame, size_t len) {
            lwip.input_ethernet(frame, len);
        },
        // on_mux_rx (runs on USB/lwIP thread)
        [&](const uint8_t* data, size_t len) { phone_link.on_usb_rx(data, len); },
        // on_tick (runs on USB/lwIP thread every <=5ms)
        [&]() {
            lwip.poll();
            airplay.poll_timers(now_ms());
        });

    usb.start();

    wireless->start();

    // Configure USB QuickTime wired mirroring callbacks
    {
        QtMirrorClientCallbacks qcbs;
        qcbs.on_state = [&](const std::string& st) {
            if (!ui) return;
            if (!mirror_active.load(std::memory_order_acquire)) return;
            if (st == "waiting" || st == "connecting") {
                // The last picture must not stay: it would hide the page with the way back to CarPlay.
                video_live.store(false);
                if (renderer) renderer->clear_video();
                decoder.reset();
                if (mirror_audio_started.exchange(false, std::memory_order_acq_rel)) audio.on_audio_stopped(100);
            } else if (st == "unplugged") {
                ui->show_alert(localized("手机已拔出，自动退回 CarPlay", "iPhone unplugged. Returning to CarPlay."));
                want_mirror_mode.store(false, std::memory_order_release);
            }
            if (st == "waiting") ui->set_mirror_state(AppUi::MirrorState::WaitingUsb);
            else if (st == "connecting") ui->set_mirror_state(AppUi::MirrorState::Connecting);
            else if (st == "streaming") ui->set_mirror_state(AppUi::MirrorState::Streaming);
            else if (st == "trust") ui->show_alert(localized("请解锁 iPhone / iPad，并点「信任」",
                                                            "Unlock your iPhone / iPad and tap “Trust”."));
        };
        qcbs.on_video_config = [&](uint32_t w, uint32_t h, const Bytes& avcc) {
            if (headless || !mirror_active.load(std::memory_order_acquire)) return;
            LOGI(kTag, "USB mirror video config %ux%u (avcC=%zuB)", w, h, avcc.size());
            if (ui) ui->set_mirror_landscape(w > h);
            video_live.store(true);
            decoder.push_config(VideoCodec::H264, avcc);
        };
        qcbs.on_video_frame = [&](const uint8_t* data, size_t len) {
            if (headless || !mirror_active.load(std::memory_order_acquire)) return;
            decoder.push_packet(Bytes(data, data + len));
        };
        qcbs.on_audio_config = [&](const QtAudioConfig& cfg) {
            if (!mirror_active.load(std::memory_order_acquire)) return;
            std::lock_guard<std::mutex> lk(mirror_audio_mu);
            mirror_audio_fmt.sample_rate = cfg.sample_rate > 0 ? static_cast<int>(cfg.sample_rate) : 48000;
            mirror_audio_fmt.channels = cfg.channels > 0 ? static_cast<int>(cfg.channels) : 2;
            mirror_audio_fmt.lpcm_le = true;
            if (!mirror_audio_started.exchange(true, std::memory_order_acq_rel)) {
                audio.on_audio_started(100, mirror_audio_fmt);
            }
        };
        qcbs.on_audio_frame = [&](const uint8_t* data, size_t len) {
            if (!mirror_active.load(std::memory_order_acquire)) return;
            AudioFormat fmt_copy;
            {
                std::lock_guard<std::mutex> lk(mirror_audio_mu);
                if (!mirror_audio_started.exchange(true, std::memory_order_acq_rel)) {
                    audio.on_audio_started(100, mirror_audio_fmt);
                }
                fmt_copy = mirror_audio_fmt;
            }
            audio.on_audio_payload(100, fmt_copy, data, len, 0);
        };
        qt_mirror.set_callbacks(std::move(qcbs));
        qt_mirror.set_pairings_dir(pairings_dir);
    }

    // Monitor Tesla Park gear (safety interlock for USB mirroring) and day/night mode (auto dark CarPlay)
    {
        VehicleStateMonitor::Callbacks vcbs;
        vcbs.on_park_changed = [&](bool parked) {
            if (!parked && (mirror_active.load(std::memory_order_acquire) ||
                            want_mirror_mode.load(std::memory_order_acquire))) {
                LOGI(kTag, "left Park while USB mirroring active; returning to CarPlay");
                mirror_auto_exit_alert.store(true, std::memory_order_release);
                want_mirror_mode.store(false, std::memory_order_release);
            }
        };
        vcbs.on_night_changed = [&](bool night) {
            LOGI(kTag, "syncing CarPlay nightMode=%d", night ? 1 : 0);
            hub.send_night_mode(night);
        };
        vcbs.on_cell_only_changed = [&](bool cell_only) {
            if (media_panel) media_panel->set_cell_only(cell_only);
        };
        vehicle_state.set_callbacks(std::move(vcbs));
        vehicle_state.start();
    }

    LOGI(kTag, "carplayd running (press Ctrl-C or SIGTERM to stop cleanly)");

    // Watches over calls: is there a microphone signal, and does the car's own hands-free have the call?
    bool mic_warned = false, factory_call = false, silent_call_told = false;
    uint64_t next_mic_log = 0, next_call_check = 0, last_mic_ms = 0;
    const auto db = [](double v) { return v > 0 ? 20.0 * std::log10(v / 32768.0) : -120.0; };
    while (!g_stop.load()) {
        ::usleep(100000);
        const bool want_m = want_mirror_mode.load(std::memory_order_acquire);
        const bool cur_m = mirror_active.load(std::memory_order_acquire);
        if (want_m && !cur_m) {
            if (vehicle_state.parked_state() == 0) {
                want_mirror_mode.store(false, std::memory_order_release);
                if (ui) ui->show_alert(localized("请先挂入 P 挡再开启有线屏幕镜像",
                                                 "Shift into Park before starting wired screen mirroring"));
            } else {
                LOGI(kTag, "switching to P-gear USB QuickTime wired screen mirroring...");
                mirror_active.store(true, std::memory_order_release);
                if (ui) ui->set_mirror_state(AppUi::MirrorState::WaitingUsb);
                arbiter.set_wireless_enabled(false);
                usb.set_paused(true);
                usb.wait_idle(2500);
                wireless->wait_closed(1500);
                video_live.store(false);
                if (renderer) renderer->clear_video();
                decoder.reset();
                if (!headless) apply_window_layout(true);
                qt_mirror.start(1920, 1200);
            }
        } else if (!want_m && cur_m) {
            LOGI(kTag, "exiting USB QuickTime wired screen mirroring, returning to CarPlay...");
            qt_mirror.stop();
            mirror_active.store(false, std::memory_order_release);
            if (mirror_audio_started.exchange(false, std::memory_order_acq_rel)) {
                audio.on_audio_stopped(100);
            }
            video_live.store(false);
            if (renderer) renderer->clear_video();
            decoder.reset();
            if (ui) ui->set_mirror_state(AppUi::MirrorState::Off);
            bool saved_full = false;
            bool saved_wireless = false;
            {
                std::lock_guard<std::mutex> lk(settings_mu);
                saved_full = settings.fullscreen;
                saved_wireless = (settings.connection == ConnectionMode::PreferWired);
            }
            if (!headless) apply_window_layout(saved_full);
            arbiter.set_wireless_enabled(saved_wireless);
            usb.set_paused(false);
            if (mirror_auto_exit_alert.exchange(false, std::memory_order_acq_rel) && ui) {
                ui->show_alert(localized("已离开 P 挡，自动退回 CarPlay", "Left Park. Returning to CarPlay."));
            }
        }
        const uint64_t now = now_ms();
        if (now >= next_mic_log) {
            next_mic_log = now + 1000;
            static int seconds = 0;
            // mic_report() starts a new measuring interval, so it is only taken when it is due.
            if (++seconds % 5 == 0) {
                const AudioEngine::MicReport mic = audio.mic_report();
                if (!mic.running || mic.ms < last_mic_ms) mic_warned = false; // over, or another one
                last_mic_ms = mic.running ? mic.ms : 0;
                if (mic.running) {
                    LOGI(kTag, "microphone (%s) %llu s: level peak %.0f dB rms %.0f dB, %llu packets, %llu read errors%s",
                         mic.audio_type.c_str(), static_cast<unsigned long long>(mic.ms / 1000), db(mic.recent_peak),
                         db(mic.recent_rms), static_cast<unsigned long long>(mic.packets),
                         static_cast<unsigned long long>(mic.errors), mic.failed ? ", NOT OPEN" : "");
                    if (mic.ms >= 4000 && mic.silent() && !mic_warned) {
                        mic_warned = true;
                        LOGE(kTag, "NO MICROPHONE SIGNAL after %llu ms (%s)", static_cast<unsigned long long>(mic.ms),
                             mic.failed ? "cannot be opened" : mic.frames ? "only zeros" : "no data at all");
                        if (ui) ui->show_alert(localized("没有收到麦克风声音，对方可能听不见你说话",
                                                         "No microphone audio detected. The other side may not hear you."));
                    }
                }
            }
        }
        if (now >= next_call_check) {
            next_call_check = now + 2000;
            const bool call = session_link.load() != LinkKind::None && factory_call_active();
            if (call != factory_call) {
                factory_call = call;
                silent_call_told = false;
                call_recovery.on_car_call(call);
                LOGI(kTag, "call over the car's own Bluetooth %s", call ? "started" : "ended");
            }
        }
        // The car's hands-free profile mutes other sound during its call, also a CarPlay call's.
        if (factory_call && in_call.load() && !silent_call_told) {
            silent_call_told = true;
            LOGW(kTag, "the call's sound is on CarPlay while the car's own Bluetooth has the call: it will not be heard");
            if (ui) ui->show_alert(localized(
                "通话声音在 CarPlay，车里听不到。请在手机通话界面点“音频”，选择车机蓝牙",
                "This call will not be heard over CarPlay. In the iPhone call controls, choose the car's Bluetooth as the audio output."));
        }
        if (call_recovery.due(now) && session_link.load() == LinkKind::Wired && !in_call.load() &&
            !mirror_active.load(std::memory_order_acquire) && usb.is_connected()) {
            LOGI(kTag, "music plays but did not come back to CarPlay after the call: reconnecting");
            arbiter.cable_restarting(now_ms());
            usb.request_restart();
        }
    }

    LOGI(kTag, "Shutting down carplayd...");
    vehicle_state.stop();
    qt_mirror.stop();
    wireless->request_stop(); // winds up while the rest does; waited for last
    usb.stop();
    phone_link.stop();
    if (touch) touch->stop();
    hub.close(); // nothing may start sound or picture again
    if (renderer) renderer->stop();
    decoder.stop();
    audio.stop();
    wireless->stop();
    if (media_panel) media_panel->stop();
    LOGI(kTag, "carplayd exited cleanly");
    return 0;
}
