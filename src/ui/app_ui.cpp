#include "ui/app_ui.h"
#include "common/display_layout.h"
#include "common/log.h"

#include <algorithm>
#include <cmath>
#include <optional>

#ifndef CARPLAY_VERSION
#define CARPLAY_VERSION "dev"
#endif

namespace carplay {

namespace {
constexpr int kExitPillW = 168; // "退出投屏"
constexpr int kExitPillWEn = 196; // "Exit mirror"
constexpr uint64_t kConnectTimeoutMs = 45000; // "connecting" this long is shown as a failure
constexpr uint64_t kReplugGraceMs = 10000;    // phone away this long while applying = unplugged
constexpr uint64_t kConfirmMs = 4000;
constexpr uint64_t kNoticeMs = 3500;
constexpr uint64_t kSwitchingMs = 25000; // the same for the car's Wi-Fi
constexpr uint64_t kCallingMs = 60000; // no news of the call for so long: the button is back
constexpr uint64_t kAlertMs = 12000;
constexpr uint64_t kResizeSettleMs = 120;
constexpr float kOpenMs = 240, kCloseMs = 200;
constexpr float kDragSlop = 14;

constexpr Color kText = rgb(0xF4F5F8);
constexpr Color kTextDim = rgb(0x9BA1AE);
constexpr Color kAccent = rgb(0x9A7BFF);
constexpr Color kAccentFrom = rgb(0x8F63FF);
constexpr Color kAccentTo = rgb(0x5E3BE8);
constexpr Color kAmber = rgb(0xF5B041);
constexpr Color kRed = rgb(0xF0565B);
constexpr Color kPanel = rgb(0x1A1C25);
constexpr Color kTile = rgb(0x282B37);
constexpr Color kTilePressed = rgb(0x353949);
constexpr Color kTileInset = rgb(0x1E202B);
constexpr Color kLine = rgb(0xFFFFFF, 0.08f);

const char* tr(bool en, const char* zh, const char* english) { return en ? english : zh; }

std::string car_name(const WirelessStatus& s) { return s.car_name.empty() ? "Tesla Model 3" : s.car_name; }

std::string phone_key(const PairedPhone& p) { return p.wired_id + "|" + p.wireless_id; }

// The iPhone's pairings that may go. Not what is in use: it would not take effect before the end.
struct Forgettable {
    bool wired = false, wireless = false;
};
Forgettable forgettable(const PairedPhone& p, const std::string& wired_in_use, const std::string& wireless_in_use) {
    return {!p.wired_id.empty() && p.wired_id != wired_in_use,
            !p.wireless_id.empty() && p.wireless_id != wireless_in_use};
}

// Greedy wrap for Chinese text; prefers to break after punctuation.
std::vector<std::string> wrap(Font& f, const std::string& s, float size, float max_w) {
    std::vector<std::string> lines;
    std::string rest = s;
    while (!rest.empty() && f.measure(rest, size) > max_w) {
        size_t cut = 0, good = 0;
        for (size_t i = 0; i < rest.size();) {
            size_t n = 1;
            while (i + n < rest.size() && (static_cast<unsigned char>(rest[i + n]) & 0xC0) == 0x80) ++n;
            if (f.measure(rest.substr(0, i + n), size) > max_w) break;
            i += n;
            cut = i;
            const std::string ch = rest.substr(i - n, n);
            if (ch == "，" || ch == "；" || ch == "。" || ch == " ") good = i;
        }
        if (cut == 0) break;
        const size_t at = good ? good : cut;
        lines.push_back(rest.substr(0, at));
        rest = rest.substr(at);
    }
    if (!rest.empty()) lines.push_back(rest);
    return lines;
}

// iPhones name themselves "Dad’s iPhone"; Chinese fonts draw that apostrophe full width.
std::string display_name(const std::string& name) {
    if (name.empty()) return "iPhone";
    std::string out = name;
    const std::string curly = "’";
    for (size_t i; (i = out.find(curly)) != std::string::npos;) out.replace(i, curly.size(), "'");
    return out;
}

float ease_out(float t) {
    const float k = 1.0f - t;
    return 1.0f - k * k * k;
}

void draw_sliders_icon(Canvas& c, float cx, float cy, float size, Color col, Color knob_bg) {
    const float h = size / 2, w = size * 0.10f, r = size * 0.15f;
    const float ys[2] = {cy - size * 0.24f, cy + size * 0.24f};
    const float ks[2] = {cx + size * 0.18f, cx - size * 0.18f};
    for (int i = 0; i < 2; ++i) {
        c.line(cx - h, ys[i], cx + h, ys[i], w, col);
        c.circle(ks[i], ys[i], r + w * 0.6f, knob_bg);
        c.circle(ks[i], ys[i], r, col);
    }
}
} // namespace

AppUi::AppUi(std::string font_path, UiActions actions) : actions_(std::move(actions)) {
    font_.load(font_path);
}

// --- State ------------------------------------------------------------------------------------

void AppUi::set_saved_settings(const Settings& s) {
    std::lock_guard<std::mutex> lk(mu_);
    saved_ = s;
    draft_ = s;
}

void AppUi::set_phase(LinkPhase p) {
    std::lock_guard<std::mutex> lk(mu_);
    phase_ = p;
    phase_since_ = now_ms();
}

void AppUi::set_blocked_phone(std::string name) {
    std::lock_guard<std::mutex> lk(mu_);
    blocked_phone_ = std::move(name);
}

void AppUi::set_car_name(std::string name) {
    std::lock_guard<std::mutex> lk(mu_);
    car_name_ = std::move(name);
}

void AppUi::show_alert(std::string text) {
    std::lock_guard<std::mutex> lk(mu_);
    alert_ = std::move(text);
    alert_until_ = now_ms() + kAlertMs;
}

void AppUi::set_slow_wifi(int time) {
    std::lock_guard<std::mutex> lk(mu_);
    slow_wifi_ = time;
}

void AppUi::set_wireless(const WirelessStatus& s) {
    std::lock_guard<std::mutex> lk(mu_);
    const bool pairing_over = wireless_.phase == WirelessPhase::Pairing && s.phase != WirelessPhase::Pairing;
    // Only what the page or the drawer does not say anyway.
    if (pairing_over && s.issue == WirelessIssue::Bluetooth) {
        notice_ = tr(saved_.english, "蓝牙服务没有响应，请稍后再试", "Bluetooth is not responding. Try again.");
        notice_until_ = now_ms() + kNoticeMs;
    }
    if (s.phase != WirelessPhase::Waiting) calling_ = false;
    if (s.issue != WirelessIssue::WifiOff) switching_until_ = 0;
    wireless_ = s;
}

void AppUi::wifi_stays_off() {
    std::lock_guard<std::mutex> lk(mu_);
    if (std::exchange(switching_until_, 0) == 0) return;
    notice_ = tr(saved_.english, "没能打开，请在车机的设置里打开 Wi-Fi",
                  "Could not turn on Wi-Fi. Enable it in the car's settings.");
    notice_until_ = now_ms() + 2 * kNoticeMs;
}

void AppUi::call_unanswered() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!std::exchange(calling_, false)) return;
    notice_ = tr(saved_.english, "没有找到手机，请确认手机蓝牙已打开",
                  "iPhone not found. Make sure Bluetooth is on.");
    notice_until_ = now_ms() + 2 * kNoticeMs;
}

void AppUi::set_phones(std::vector<PairedPhone> phones, std::string wired_in_use, std::string wireless_in_use) {
    std::lock_guard<std::mutex> lk(mu_);
    phones_ = std::move(phones);
    wired_in_use_ = std::move(wired_in_use);
    wireless_in_use_ = std::move(wireless_in_use);
    for (const auto& p : phones_) if (!p.wireless_id.empty()) guide_open_ = false;
}

void AppUi::set_session(bool active, const std::string& phone_name, int fps, LinkKind link) {
    std::lock_guard<std::mutex> lk(mu_);
    session_active_ = active;
    session_link_ = active ? link : LinkKind::None;
    session_phone_ = phone_name;
    session_fps_ = fps;
    if (!active) {
        session_codec_.clear();
        in_call_ = false;
    }
}

void AppUi::set_video_info(const std::string& codec) {
    std::lock_guard<std::mutex> lk(mu_);
    session_codec_ = codec;
}

void AppUi::set_in_call(bool in_call) {
    std::lock_guard<std::mutex> lk(mu_);
    in_call_ = in_call;
}

void AppUi::set_mirror_state(MirrorState st) {
    std::lock_guard<std::mutex> lk(mu_);
    mirror_state_ = st;
    if (st != MirrorState::Off) close_locked();
}

void AppUi::show_notice(std::string text) {
    std::lock_guard<std::mutex> lk(mu_);
    notice_ = std::move(text);
    notice_until_ = now_ms() + kNoticeMs;
}

void AppUi::open_panel() {
    std::lock_guard<std::mutex> lk(mu_);
    if (panel_open_) return;
    panel_open_ = true;
    draft_ = saved_;
    scroll_ = 0;
    advanced_open_ = false;
    status_open_ = false;
    expanded_.clear();
    confirm_ = Hit::None;
    notice_.clear();
    touching_ = dragging_ = false;
    pressed_ = Hit::None;
}

void AppUi::close_panel() {
    std::lock_guard<std::mutex> lk(mu_);
    close_locked();
}

bool AppUi::english() const {
    std::lock_guard<std::mutex> lk(mu_);
    return saved_.english;
}

void AppUi::close_locked() {
    panel_open_ = false;
    pressed_ = Hit::None;
    dragging_ = false;
    guide_open_ = false;
}

bool AppUi::wants_touch() const {
    std::lock_guard<std::mutex> lk(mu_);
    return panel_open_ || page_visible_ || mirror_state_ != MirrorState::Off;
}

bool AppUi::on_note(const HidTouchContact& c) const {
    std::lock_guard<std::mutex> lk(mu_);
    if (win_w_ <= 0) return false;
    const PixelSize va = view_area_size(view_area_for_window(win_w_, win_h_));
    const float x = c.x * static_cast<float>(win_w_) / va.w;
    const float y = c.y * static_cast<float>(win_h_) / va.h;
    if (note_rect_.w > 0 && note_rect_.contains(x, y)) return true;
    return quick_rect_.w > 0 && quick_rect_.contains(x, y);
}

bool AppUi::has_alert(uint64_t now) const {
    std::lock_guard<std::mutex> lk(mu_);
    if ((!alert_.empty() && now < alert_until_) || shows_note_locked(now)) return true;
    // Keep the render loop responsive around the fullscreen shortcut's reveal/hide
    // transitions, even when a finger tap did not produce a new CarPlay video frame.
    return quick_full_video_ && (quick_visible_ || now < quick_until_ + 250);
}

AppUi::Page AppUi::current_page_locked(uint64_t now) const {
    if (mirror_state_ == MirrorState::WaitingUsb) return Page::MirrorWaiting;
    if (mirror_state_ == MirrorState::Connecting || mirror_state_ == MirrorState::Streaming) {
        return Page::MirrorConnecting;
    }
    const uint64_t age = now > phase_since_ ? now - phase_since_ : 0;
    if (wireless_.phase == WirelessPhase::Pairing) return Page::WirelessPairing;
    // The cable has the say, except where it waits for the user or got stuck.
    const bool cable_stuck = phase_ == LinkPhase::WaitingUsb || phase_ == LinkPhase::WaitingTrust ||
                             phase_ == LinkPhase::Failed || phase_ == LinkPhase::Blocked || age >= kConnectTimeoutMs;
    if (cable_stuck && wireless_.phase == WirelessPhase::Connecting) {
        return applying_ ? Page::Applying : Page::WirelessConnecting;
    }
    switch (phase_) {
        case LinkPhase::WaitingTrust: return Page::WaitingTrust;
        case LinkPhase::Failed: return Page::Failed;
        case LinkPhase::Blocked: return Page::FactoryPaired;
        case LinkPhase::WaitingUsb:
            // Calling a phone back over the air takes longer than the cable's restart.
            if (applying_ && (age < kReplugGraceMs || applying_link_ == LinkKind::Wireless)) return Page::Applying;
            switch (wireless_.phase) {
                case WirelessPhase::NoPhone: return Page::WirelessNoPhone;
                case WirelessPhase::Unavailable:
                    if (wireless_.issue == WirelessIssue::BluetoothStarting) return Page::WaitingBluetooth;
                    return wireless_.issue == WirelessIssue::FactoryPairing ? Page::FactoryPaired : Page::WirelessUnavailable;
                case WirelessPhase::Off: return Page::WaitingUsb;
                default: return Page::WaitingAny;
            }
        case LinkPhase::Connecting:
            if (age >= kConnectTimeoutMs) return Page::Failed;
            return applying_ ? Page::Applying : Page::Connecting;
    }
    return Page::WaitingUsb;
}

bool AppUi::interrupts_locked() const {
    return draft_.needs_reconnect(saved_) ||
           (session_link_ == LinkKind::Wireless && draft_.connection == ConnectionMode::WiredOnly);
}

std::string AppUi::hint_locked(uint64_t now) const {
    if (!notice_.empty() && now < notice_until_) return notice_;
    if (draft_ == saved_) return {};
    const bool en = draft_.english;
    if (!interrupts_locked()) return tr(en, "立即生效，不中断连接", "Applies immediately without disconnecting");
    if (in_call_) return tr(en, "通话中，挂断后再应用", "In a call — apply after hanging up");
    if (session_link_ == LinkKind::Wireless && draft_.connection == ConnectionMode::WiredOnly) {
        return tr(en, "会断开现在的无线连接", "Will disconnect the current wireless connection");
    }
    if (phone_connected_locked()) return tr(en, "画面和声音会短暂中断", "Video and audio will briefly interrupt");
    return tr(en, "下次连接手机时生效", "Applies on the next phone connection");
}

// --- Touch ------------------------------------------------------------------------------------

const AppUi::HitBox* AppUi::find_hit_locked(float x, float y) const {
    static const HitBox kOutside{{}, Hit::Done, 1, false};
    static const HitBox kNote{{}, Hit::CloseNote, 0, false};
    static const HitBox kQuickCard{{}, Hit::QuickCard, 0, false};
    if (!panel_open_) {
        if (note_rect_.w > 0 && note_rect_.contains(x, y)) return &kNote;
        if (quick_rect_.w > 0 && quick_rect_.contains(x, y)) return &kQuickCard;
        if (page_visible_) for (const auto& h : page_hits_) if (h.rect.contains(x, y)) return &h;
        return nullptr;
    }
    if (!panel_rect_.contains(x, y)) return x < panel_rect_.x ? &kOutside : nullptr;
    const float lx = x - panel_rect_.x, ly = y - panel_rect_.y;
    for (const auto& h : panel_hits_) {
        if (h.scrolls && !body_rect_.contains(lx, ly)) continue;
        if (h.rect.contains(lx, ly)) return &h;
    }
    return nullptr;
}

void AppUi::press_locked(float x, float y) {
    touching_ = true;
    dragging_ = false;
    down_x_ = last_x_ = x;
    down_y_ = last_y_ = y;
    scroll_at_down_ = scroll_;
    const HitBox* h = find_hit_locked(x, y);
    pressed_ = h ? h->id : Hit::None;
    pressed_index_ = h ? h->index : 0;
}

void AppUi::move_locked(float x, float y) {
    last_x_ = x;
    last_y_ = y;
    const float max_scroll = std::max(0.0f, content_h_ - body_rect_.h);
    if (!dragging_ && panel_open_ && max_scroll > 0 && std::fabs(y - down_y_) > kDragSlop &&
        body_rect_.contains(down_x_ - panel_rect_.x, down_y_ - panel_rect_.y)) {
        dragging_ = true;
        pressed_ = Hit::None;
    }
    if (dragging_) scroll_ = std::clamp(scroll_at_down_ + down_y_ - y, 0.0f, max_scroll);
}

void AppUi::on_touch(const std::vector<HidTouchContact>& contacts) {
    enum class Todo { None, Apply, Forget, Pair, Connect, WifiOn, Mirror } todo = Todo::None;
    Settings apply_settings;
    PairedPhone forget;
    bool pair_on = false;
    bool mirror_on = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        int down = 0;
        for (const auto& c : contacts) down += c.down ? 1 : 0;
        if (contacts.empty() || down > 1 || win_w_ <= 0) {
            // Cancelled, or a second finger joined: not a tap any more.
            pressed_ = Hit::None;
            dragging_ = false;
            touching_ = !contacts.empty();
            return;
        }
        const PixelSize va = view_area_size(view_area_for_window(win_w_, win_h_));
        const float x = contacts[0].x * static_cast<float>(win_w_) / va.w;
        const float y = contacts[0].y * static_cast<float>(win_h_) / va.h;
        if (down == 1 && !touching_) {
            press_locked(x, y);
            return;
        }
        move_locked(x, y);
        if (down == 1) return;

        touching_ = false;
        const bool was_drag = dragging_;
        const Hit pressed = pressed_;
        const int index = pressed_index_;
        dragging_ = false;
        pressed_ = Hit::None;
        const HitBox* h = find_hit_locked(x, y);
        if (!was_drag && !panel_open_ && !page_visible_ && mirror_state_ == MirrorState::Streaming &&
            (!h || h->id != Hit::QuickCard)) {
            // Tapping anywhere on the mirrored phone video toggles the exit button overlay.
            const uint64_t now = now_ms();
            quick_until_ = (now < quick_until_) ? 0 : (now + 4000);
            return;
        }
        if (was_drag || !h || h->id != pressed || h->index != index) return;

        const uint64_t now = now_ms();
        const bool forgets = pressed == Hit::ForgetWired || pressed == Hit::ForgetWireless || pressed == Hit::ForgetAll;
        if (!forgets) confirm_ = Hit::None;
        switch (pressed) {
            case Hit::None: break;
            case Hit::OpenSettings:
                panel_open_ = true;
                draft_ = saved_;
                scroll_ = 0;
                advanced_open_ = false;
                status_open_ = false;
                expanded_.clear();
                notice_.clear();
                break;
            case Hit::Done: close_locked(); break;
            case Hit::CloseNote: slow_wifi_closed_ = slow_wifi_; break;
            case Hit::Language: draft_.english = (index == 1); break;
            case Hit::ToggleMirror:
                mirror_on = (index == 1);
                todo = Todo::Mirror;
                break;
            case Hit::QuickCard:
                if (now < quick_until_) {
                    const int exit_w = saved_.english ? kExitPillWEn : kExitPillW;
                    if (quick_mode_ == 3 && x < quick_rect_.x + quick_rect_.w - exit_w) {
                        mirror_zoom_ = static_cast<MirrorZoom>((static_cast<int>(mirror_zoom_.load()) + 1) % 3);
                        quick_until_ = now + 4000;
                    } else if (quick_mode_ == 3) {
                        mirror_on = false;
                        todo = Todo::Mirror;
                    } else if (quick_mode_ == 2) {
                        mirror_on = true;
                        todo = Todo::Mirror;
                    } else if (saved_.fullscreen) {
                        apply_settings = saved_;
                        apply_settings.fullscreen = false;
                        todo = Todo::Apply;
                    }
                } else {
                    // Hidden shortcut: the first tap on its bottom-right corner reveals it.
                    quick_until_ = now + 4000;
                }
                break;
            case Hit::Connection:
                draft_.connection = index == 1 ? ConnectionMode::PreferWired : ConnectionMode::WiredOnly;
                break;
            case Hit::PairWireless:
                pair_on = index == 1;
                todo = Todo::Pair;
                break;
            case Hit::SwitchWifiOn:
                if (now < switching_until_) break;
                switching_until_ = now + kSwitchingMs;
                notice_.clear();
                todo = Todo::WifiOn;
                break;
            case Hit::ConnectWireless:
                if (calling_ && now < calling_until_) break;
                calling_ = true;
                calling_until_ = now + kCallingMs;
                notice_.clear();
                todo = Todo::Connect;
                break;
            case Hit::Size: draft_.size_level = index; break;
            case Hit::Layout: draft_.fullscreen = (index == 1); break;
            case Hit::Fps: draft_.fps = index; break;
            case Hit::Codec: draft_.hevc = index == 1; break;
            case Hit::ToggleAdvanced:
                advanced_open_ = !advanced_open_;
                if (advanced_open_) scroll_to_ = ScrollTo::Advanced;
                break;
            case Hit::ReverseRestore: draft_.reverse_restore = index == 1; break;
            case Hit::BgRender: draft_.bg_render = index == 1; break;
            case Hit::MediaPanel: draft_.media_panel = index == 1; break;
            case Hit::ToggleStatus:
                status_open_ = !status_open_;
                if (status_open_) scroll_to_ = ScrollTo::End; // the details open below the fold
                break;
            case Hit::TogglePhone: {
                if (index < 0 || index >= static_cast<int>(phones_.size())) break;
                const std::string key = phone_key(phones_[index]);
                expanded_ = expanded_ == key ? std::string() : key;
                if (!expanded_.empty()) scroll_to_ = ScrollTo::Phone;
                break;
            }
            case Hit::ForgetWired:
            case Hit::ForgetWireless:
            case Hit::ForgetAll: {
                if (index < 0 || index >= static_cast<int>(phones_.size())) break;
                const PairedPhone& p = phones_[index];
                if (phone_key(p) != expanded_) break; // the list changed under the finger
                const Forgettable can = forgettable(p, wired_in_use_, wireless_in_use_);
                const bool wired = pressed != Hit::ForgetWireless, wireless = pressed != Hit::ForgetWired;
                if ((wired && !can.wired) || (wireless && !can.wireless)) break;
                if (confirm_ == pressed && now < confirm_until_) {
                    confirm_ = Hit::None;
                    if (wired) forget.wired_id = p.wired_id;
                    if (wireless) forget.wireless_id = p.wireless_id;
                    todo = Todo::Forget;
                } else {
                    confirm_ = pressed;
                    confirm_until_ = now + kConfirmMs;
                }
                break;
            }
            case Hit::Apply: {
                const bool need_reconnect = draft_.needs_reconnect(saved_);
                if (draft_ != saved_ && (!in_call_ || !interrupts_locked())) {
                    apply_settings = draft_;
                    todo = Todo::Apply;
                    // Before the reconnect starts: its first effects can reach the screen at once.
                    const bool stays = session_link_ != LinkKind::Wireless ||
                                       draft_.connection == ConnectionMode::PreferWired;
                    if (need_reconnect && phone_connected_locked() && stays) {
                        applying_ = true;
                        applying_link_ = session_link_;
                        applying_gap_seen_ = false;
                        applying_since_ = phase_since_ = now;
                    }
                }
                break;
            }
        }
        if ((pressed >= Hit::Connection && pressed <= Hit::Codec) ||
            pressed == Hit::ReverseRestore || pressed == Hit::BgRender || pressed == Hit::MediaPanel) {
            notice_.clear();
        }
    }

    if (todo == Todo::Forget && actions_.forget_phone) {
        actions_.forget_phone(forget.wired_id, forget.wireless_id);
    }
    if (todo == Todo::Pair && actions_.pair_wireless) actions_.pair_wireless(pair_on);
    if (todo == Todo::Connect && actions_.connect_wireless) actions_.connect_wireless();
    if (todo == Todo::WifiOn && actions_.switch_wifi_on) actions_.switch_wifi_on();
    if (todo == Todo::Mirror && actions_.set_usb_mirror) actions_.set_usb_mirror(mirror_on);
    if (todo == Todo::Apply && actions_.apply) {
        const ApplyResult r = actions_.apply(apply_settings);
        std::lock_guard<std::mutex> lk(mu_);
        const uint64_t now = now_ms();
        if (r != ApplyResult::Restarting) applying_ = false;
        if (r == ApplyResult::Failed) {
            notice_ = tr(saved_.english, "保存失败，请再试一次", "Save failed. Try again.");
            notice_until_ = now + kNoticeMs;
            return;
        }
        const bool wireless_on = saved_.connection == ConnectionMode::WiredOnly &&
                                 apply_settings.connection == ConnectionMode::PreferWired;
        saved_ = apply_settings;
        if (wireless_on && r != ApplyResult::Restarting &&
            std::none_of(phones_.begin(), phones_.end(), [](const PairedPhone& p) { return !p.wireless_id.empty(); })) {
            guide_open_ = true; // the next thing to do, right at the top
            scroll_ = 0;
        }
        if (r == ApplyResult::Restarting) {
            close_locked();
        } else if (r == ApplyResult::Applied) {
            notice_ = tr(saved_.english, "已保存并立即生效", "Saved and applied");
            notice_until_ = now + kNoticeMs;
        } else {
            notice_ = tr(saved_.english, "已保存，下次连接手机时生效",
                          "Saved. Applies next time the phone connects.");
            notice_until_ = now + kNoticeMs;
        }
    }
}

// --- Frame ------------------------------------------------------------------------------------

AppUi::PanelView AppUi::panel_view_locked(int w, int h, uint64_t now) const {
    PanelView v;
    v.w = w;
    v.h = h;
    v.draft = draft_;
    v.phones = phones_;
    v.wired_in_use = wired_in_use_;
    v.wireless_in_use = wireless_in_use_;
    v.expanded = expanded_;
    if (now < confirm_until_) v.confirm = confirm_;
    v.guide_open = guide_open_;
    v.pressed = pressed_;
    v.pressed_index = pressed_index_;
    v.scroll = static_cast<int>(std::lround(scroll_));
    v.advanced_open = advanced_open_;
    v.status_open = status_open_;
    v.wireless = wireless_;
    v.session = session_link_;
    v.can_apply = draft_ != saved_ && (!in_call_ || !interrupts_locked());
    v.mirror_on = mirror_state_ != MirrorState::Off;
    v.hint = hint_locked(now);
    const bool en = draft_.english;
    const char* connection_state = session_active_ ? tr(en, "已连接", "Connected")
                                                     : phone_connected_locked() ? tr(en, "正在连接", "Connecting")
                                                                                : tr(en, "未连接", "Disconnected");
    v.status.push_back({tr(en, "状态", "Status"), connection_state});
    if (session_active_) {
        v.status.push_back({tr(en, "手机", "Phone"), display_name(session_phone_)});
        v.status.push_back({tr(en, "连接方式", "Link"),
                            session_link_ == LinkKind::Wireless ? tr(en, "无线", "Wireless") : tr(en, "数据线", "Cable")});
        v.status.push_back({tr(en, "画面", "Display"), std::to_string(kCanvasWidth) + " × " + std::to_string(kCanvasHeight)});
        v.status.push_back({tr(en, "帧率", "Frame rate"),
                            en ? "Up to " + std::to_string(session_fps_) + " fps"
                               : "最高 " + std::to_string(session_fps_) + " 帧"});
        v.status.push_back({tr(en, "视频编码", "Codec"), session_codec_.empty() ? "—" : session_codec_});
    }
    v.status.push_back({tr(en, "软件版本", "Software"), CARPLAY_VERSION});
    return v;
}

AppUi::Frame AppUi::prepare(int win_w, int win_h, bool has_video, uint64_t now) {
    Frame out;
    const uint64_t dt = last_prepare_ && now > last_prepare_ ? std::min<uint64_t>(now - last_prepare_, 50) : 0;
    last_prepare_ = now;
    if (win_w != seen_w_ || win_h != seen_h_) {
        seen_w_ = win_w;
        seen_h_ = win_h;
        size_since_ = now;
    }
    const bool settled = now - size_since_ >= kResizeSettleMs;

    // A maximized Tesla app window is 1920x1200, but the top 60 px status bar and
    // bottom 100 px controls bar overlay it. Keep the settings drawer fully inside
    // the usable 1920x1040 area so its footer and Apply button stay tappable.
    const bool full_frame = win_w >= 1800 && win_h >= 1160;
    const float top_inset = full_frame ? 60.0f : 0.0f;
    const float bottom_inset = full_frame ? 100.0f : 0.0f;
    const float usable_h = std::max(1.0f, static_cast<float>(win_h) - top_inset - bottom_inset);
    const float margin = std::clamp(usable_h * 0.02f, 10.0f, 24.0f);
    const int panel_w = static_cast<int>(std::min(std::clamp(win_w * 0.42f, 480.0f, 560.0f),
                                                  win_w - 2 * margin));
    const int panel_h = static_cast<int>(usable_h - 2 * margin);

    PageView page;
    PanelView panel;
    bool panel_open = false;
    bool quick_visible = false;
    int quick_mode = 0;
    std::string alert;
    bool note = false;
    bool alert_en = false;
    bool quick_en = false;
    RectF pressed_button;
    {
        std::lock_guard<std::mutex> lk(mu_);
        win_w_ = win_w;
        win_h_ = win_h;
        page_visible_ = !has_video;
        if (has_video) phase_since_ = now;
        if (applying_) {
            if (!has_video) applying_gap_seen_ = true;
            if ((has_video && applying_gap_seen_) || now >= applying_since_ + kConnectTimeoutMs) {
                applying_ = false;
            }
        }
        panel_open = panel_open_;
        // The bottom-right quick shortcut is intentionally disabled: in card mode a stray tap
        // at that corner entered P-gear USB screen mirroring, and fullscreen is unusable on
        // 2026.26.300 (QtCar powers off the drive rail when the CarPlay window maximizes).
        (void)has_video;
        const bool has_quick = quick_mode != 0;
        if (quick_mode != quick_mode_) {
            quick_mode_ = quick_mode;
            quick_full_video_ = has_quick;
            if (quick_mode == 1 || quick_mode == 3) quick_until_ = now + 4000;
            else quick_until_ = 0; // card-mode mirror shortcut stays hidden until bottom-right tap
        }
        quick_visible = has_quick && now < quick_until_;
        page.w = win_w;
        page.h = win_h;
        page.english = saved_.english;
        page.page = current_page_locked(now);
        if (page.page == Page::WirelessPairing) page.pairing = wireless_;
        page.calling = page.page == Page::WaitingAny && calling_ && now < calling_until_;
        if (page.page == Page::WirelessUnavailable) {
            page.issue = wireless_.issue;
            page.phone = wireless_.phone;
        }
        page.switching = page.issue == WirelessIssue::WifiOff && now < switching_until_;
        if (page.page == Page::FactoryPaired) {
            page.on_cable = phase_ == LinkPhase::Blocked;
            page.phone = page.on_cable ? blocked_phone_ : wireless_.phone;
            page.car = car_name_.empty() ? "Tesla Model 3" : car_name_;
        }
        if (now < alert_until_) alert = alert_;
        note = shows_note_locked(now);
        if (note) {
            alert = tr(saved_.english,
                       "车机连着 2.4G Wi-Fi，CarPlay 可能卡顿。建议换 5G Wi-Fi，或断开当前的 Wi-Fi",
                       "The car is on 2.4 GHz Wi-Fi; CarPlay may stutter. Use 5 GHz or disconnect the car's Wi-Fi.");
        }
        alert_en = saved_.english;
        quick_en = saved_.english;
        page.first_time = std::none_of(phones_.begin(), phones_.end(),
                                       [](const PairedPhone& p) { return !p.wired_id.empty(); });
        if (!panel_open_ && now < notice_until_) page.notice = notice_;
        if (!panel_open_ && pressed_ != Hit::None) {
            for (const auto& h : page_hits_) if (h.id == pressed_ && h.index == pressed_index_) pressed_button = h.rect;
        }
        if (panel_open || panel_pos_ > 0) panel = panel_view_locked(panel_w, panel_h, now);
    }

    if (!alert.empty()) {
        if (alert != drawn_alert_ || win_w != drawn_alert_w_ || win_h != drawn_alert_h_) {
            draw_alert(alert, note, win_w, win_h, alert_en);
            drawn_alert_ = alert;
            drawn_alert_w_ = win_w;
            drawn_alert_h_ = win_h;
            out.alert_changed = true;
        }
        out.alert = &alert_canvas_;
        out.alert_rect = {std::round((win_w - alert_canvas_.width()) / 2.0f), std::round(top_inset + margin * 1.5f),
                          static_cast<float>(alert_canvas_.width()), static_cast<float>(alert_canvas_.height())};
    } else if (!drawn_alert_.empty()) {
        drawn_alert_.clear();
        alert_canvas_ = Canvas();
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        note_rect_ = note ? out.alert_rect : RectF{};
    }

    // Bottom-right auto-hiding shortcut pill:
    //   mode 1 (fullscreen CarPlay): "卡片" (shrink back to card)
    //   mode 2 (card CarPlay):       "投屏" (enter P-gear USB wired screen mirroring)
    //   mode 3 (wired mirroring):    "退出投屏" (exit mirroring and return to CarPlay)
    RectF quick_rect{};
    if (quick_mode != 0) {
        const int zoom = quick_mode == 3 && mirror_landscape_.load() ? static_cast<int>(mirror_zoom_.load()) : -1;
        const int zw = zoom >= 0 ? 118 : 0; // zoom button left of the exit button
        const int exit_w = quick_en ? kExitPillWEn : kExitPillW;
        const int bw = quick_mode == 3 ? exit_w + zw : 132;
        constexpr int bh = 60;
        const int right = win_w >= 1800 ? (win_w - 100) : (win_w - 28);
        const int bottom = win_h >= 1160 ? (win_h - 16) : (win_h - 18);
        quick_rect = {static_cast<float>(right - bw), static_cast<float>(bottom - bh),
                      static_cast<float>(bw), static_cast<float>(bh)};
        if (!quick_drawn_ || quick_canvas_w_ != bw || quick_canvas_h_ != bh || quick_drawn_mode_ != quick_mode ||
            quick_drawn_zoom_ != zoom || quick_drawn_language_ != (quick_en ? 1 : 0)) {
            quick_canvas_.resize(bw, bh);
            Canvas& c = quick_canvas_;
            c.reset_clip();
            c.clear();
            c.round_rect({0, 0, static_cast<float>(bw), static_cast<float>(bh)}, bh / 2.0f, kPanel.alpha(0.88f));
            c.round_rect_stroke({1, 1, bw - 2.0f, bh - 2.0f}, (bh - 2.0f) / 2.0f, 1.5f, kText.alpha(0.26f));
            if (quick_mode == 3) {
                if (zoom >= 0) {
                    static const char* const kZoomZh[] = {"铺满", "视频", "完整"};
                    static const char* const kZoomEn[] = {"Fill", "Video", "Whole"};
                    c.round_rect_stroke({20, 20, 26, 19}, 4, 2.2f, kAccent);
                    c.text(font_, (quick_en ? kZoomEn : kZoomZh)[zoom], 56, 38, 22, kText, true);
                    c.line(zw, 16, zw, bh - 16.0f, 1.5f, kText.alpha(0.26f));
                }
                c.line(zw + 22, 22, zw + 38, 38, 3.0f, kRed);
                c.line(zw + 38, 22, zw + 22, 38, 3.0f, kRed);
                c.text(font_, tr(quick_en, "退出投屏", "Exit mirror"), zw + 54, 38, 22, kText, true);
            } else if (quick_mode == 2) {
                c.round_rect_stroke({16, 17, 28, 20}, 4, 2.2f, kAccent);
                c.line(23, 42, 37, 42, 2.5f, kText.alpha(0.85f));
                c.text(font_, tr(quick_en, "投屏", "Mirror"), 58, 38, 22, kText, true);
            } else {
                // Two overlapping rounded cards as the shortcut icon, sized like a dock item.
                c.round_rect_stroke({14, 16, 26, 20}, 5, 2.2f, kText.alpha(0.90f));
                c.round_rect({21, 22, 26, 20}, 5, kAccent);
                c.text(font_, tr(quick_en, "卡片", "Card"), 58, 38, 22, kText, true);
            }
            quick_drawn_ = true;
            quick_canvas_w_ = bw;
            quick_canvas_h_ = bh;
            quick_drawn_mode_ = quick_mode;
            quick_drawn_zoom_ = zoom;
            quick_drawn_language_ = quick_en ? 1 : 0;
            out.quick_changed = true;
        }
        if (quick_visible) {
            out.quick = &quick_canvas_;
            out.quick_rect = quick_rect;
        }
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        quick_rect_ = quick_rect;
        quick_visible_ = quick_visible;
    }

    if (!has_video) {
        if (!page_drawn_ || (settled && !(page == drawn_page_))) {
            page_canvas_.resize(page.w, page.h);
            dot_anchors_.clear();
            auto buttons = draw_page(page, dot_anchors_);
            drawn_page_ = page;
            page_drawn_ = true;
            out.page_changed = true;
            std::lock_guard<std::mutex> lk(mu_);
            page_hits_ = std::move(buttons);
        }
        out.page = &page_canvas_;
        out.page_kind = drawn_page_.page;
        animate_dots(drawn_page_.page, now, out.dots);
        if (pressed_button.w > 0) { // drawn by the GPU: no need to repaint the whole page
            const float r = pressed_button.h / 2;
            out.dots.push_back({pressed_button.cx(), pressed_button.cy(), r, kText.alpha(0.16f), 0,
                                pressed_button.w / 2 - r});
        }
        // During a resize the old picture stays centred until it is redrawn.
        for (auto& d : out.dots) {
            d.x += (win_w - drawn_page_.w) / 2.0f;
            d.y += (win_h - drawn_page_.h) / 2.0f;
        }
    } else if (page_drawn_) {
        page_drawn_ = false;
        page_canvas_.resize(0, 0);
        page_canvas_ = Canvas();
    }

    if (!panel_open && panel_pos_ <= 0) {
        if (panel_drawn_) {
            panel_drawn_ = false;
            panel_canvas_ = Canvas();
        }
        return out;
    }
    panel_pos_ = std::clamp(panel_pos_ + (panel_open ? dt / kOpenMs : -(dt / kCloseMs)), 0.0f, 1.0f);
    if (!panel_drawn_ || (settled && !(panel == drawn_panel_))) {
        if (panel.w != panel_canvas_.width() || panel.h != panel_canvas_.height()) {
            panel_canvas_.resize(panel.w, panel.h);
        }
        PanelLayout layout = draw_panel(panel);
        drawn_panel_ = panel;
        panel_drawn_ = true;
        out.panel_changed = true;
        std::lock_guard<std::mutex> lk(mu_);
        panel_hits_ = std::move(layout.hits);
        body_rect_ = layout.body;
        content_h_ = layout.content_h;
        const float max_scroll = std::max(0.0f, content_h_ - body_rect_.h);
        if (scroll_to_ == ScrollTo::End && panel.status_open) {
            scroll_ = max_scroll;
        } else if ((scroll_to_ == ScrollTo::Phone && layout.phone_bottom > 0) ||
                   (scroll_to_ == ScrollTo::Advanced && panel.advanced_open)) {
            const float bottom = scroll_to_ == ScrollTo::Phone ? layout.phone_bottom : layout.advanced_bottom;
            scroll_ = std::max(scroll_, scroll_ + bottom - body_rect_.bottom());
        }
        scroll_ = std::clamp(scroll_, 0.0f, max_scroll);
        scroll_to_ = ScrollTo::None;
    }
    const float e = ease_out(panel_pos_);
    out.dim = 0.45f * e;
    out.panel = &panel_canvas_;
    out.panel_rect = {std::round(win_w - (panel_canvas_.width() + margin) * e), std::round(top_inset + margin),
                      static_cast<float>(panel_canvas_.width()), static_cast<float>(panel_canvas_.height())};
    std::lock_guard<std::mutex> lk(mu_);
    panel_rect_ = out.panel_rect;
    return out;
}

std::vector<AppUi::HitBox> AppUi::hit_boxes_for_test() const {
    std::lock_guard<std::mutex> lk(mu_);
    if (!panel_open_) return page_hits_;
    std::vector<HitBox> out = panel_hits_;
    for (auto& h : out) {
        h.rect.x += panel_rect_.x;
        h.rect.y += panel_rect_.y;
    }
    return out;
}

// --- Drawing ----------------------------------------------------------------------------------

AppUi::Steps AppUi::cable_steps(bool english, int active) {
    if (english) {
        return {{"Plug your iPhone into the car's USB port",
                 "Unlock iPhone, tap “Trust”, and enter the passcode",
                 "CarPlay will appear automatically"},
                active, ""};
    }
    return {{"用数据线把手机插到车上的 USB 接口", "解锁手机，点弹窗里的“信任”，再输入锁屏密码", "CarPlay 画面会自动出现"},
            active, ""};
}

AppUi::Steps AppUi::pairing_steps(bool english, const WirelessStatus& s) {
    const int active = s.phase != WirelessPhase::Pairing || s.issue == WirelessIssue::BluetoothStarting ? -1 :
                       s.passkey.empty() ? 1 : 2;
    if (english) {
        return {{"Open Settings > Bluetooth on your iPhone",
                 "Tap “" + car_name(s) + "”",
                 "Verify the code and tap Pair"},
                active,
                !s.passkey.empty() ? "" :
                s.phone.empty() ? "If this car is already listed, forget it and select it again"
                                : "The car's built-in Bluetooth still has: " + s.phone +
                                  ". To add it, forget it in the car, then forget this car on the iPhone."};
    }
    return {{"打开手机的“设置”，进入“蓝牙”", "点“" + car_name(s) + "”", "核对配对码，一样就点“配对”"},
            active,
            !s.passkey.empty() ? "" :
            s.phone.empty() ? "列表里已经有这辆车的话，先忽略此设备，再重新点它"
                            : "车机自带蓝牙里还有：" + s.phone + "。要添加的是其中一台的话，先在车机蓝牙里忘记它，再在手机上忽略这辆车"};
}

AppUi::Steps AppUi::forget_steps(bool english, const std::string& phone, const std::string& car, bool on_cable) {
    if (english) {
        return {{"Car: open Bluetooth settings, select “" + phone + "”, and tap Forget",
                 "iPhone: Settings > Bluetooth, forget “" + car + "”",
                 on_cable ? "CarPlay will continue automatically when done" : "Then add the wireless iPhone again here"},
                0, ""};
    }
    return {{"车机：打开“蓝牙”设置，选“" + phone + "”，点“忘记”",
             "手机：“设置” > “蓝牙”，忽略“" + car + "”",
             on_cable ? "完成后会自动进入 CarPlay，不用拔线" : "完成后，在这里重新添加无线手机"},
            0, ""};
}

// A small card near the top: the phone's picture stays usable around it.
void AppUi::draw_alert(const std::string& text, bool button, int win_w, int win_h, bool english) {
    const float s = std::clamp(win_h / 1040.0f, 0.6f, 1.25f), size = 27 * s, line_h = size * 1.5f, pad = 26 * s;
    const float max_w = std::min(win_w * 0.86f, 900 * s) - 2 * pad;
    const auto lines = wrap(font_, text, size, max_w);
    float widest = 0;
    for (const auto& l : lines) widest = std::max(widest, font_.measure(l, size));
    const float button_h = button ? size * 2.1f : 0, gap = button ? 0.6f * pad : 0;
    const int w = static_cast<int>(widest + 2 * pad), h = static_cast<int>(line_h * lines.size() + 1.5f * pad + gap + button_h);
    alert_canvas_.resize(w, h);
    Canvas& c = alert_canvas_;
    c.reset_clip();
    c.clear();
    c.round_rect({0, 0, static_cast<float>(w), static_cast<float>(h)}, 24 * s, kPanel);
    c.round_rect_stroke({0, 0, static_cast<float>(w), static_cast<float>(h)}, 24 * s, 2.5f * s, kAmber);
    float y = 0.75f * pad;
    for (const auto& l : lines) {
        c.text(font_, l, w / 2.0f, y + size * 1.12f, size, kText, false, Canvas::Align::Center);
        y += line_h;
    }
    if (button) { // to say that it can be closed; a tap anywhere on the message does it
        const float bw = size * 6.5f;
        c.round_rect({(w - bw) / 2, y + gap, bw, button_h}, button_h / 2, kText.alpha(0.14f));
        c.text(font_, tr(english, "知道了", "OK"), w / 2.0f, y + gap + button_h / 2 + size * 0.36f,
               size, kText, true, Canvas::Align::Center);
    }
}

float AppUi::draw_steps(Canvas* c, const Steps& steps, float x, float y, float w, float size) {
    const float r = size * 0.78f, indent = 2 * r + size * 0.6f, line_h = size * 1.5f;
    const float top = y;
    for (int i = 0; i < static_cast<int>(steps.text.size()); ++i) {
        const auto lines = wrap(font_, steps.text[i], size, w - indent);
        if (c) {
            const bool done = steps.active > i, now = steps.active == i;
            const float cx = x + r, cy = y + line_h / 2;
            if (now) c->circle(cx, cy, r, kAccentTo);
            else c->circle(cx, cy, r, done ? kAccentTo.alpha(0.35f) : kText.alpha(0.10f));
            if (done) {
                c->line(cx - r * 0.42f, cy + r * 0.02f, cx - r * 0.08f, cy + r * 0.36f, r * 0.17f, kText);
                c->line(cx - r * 0.08f, cy + r * 0.36f, cx + r * 0.46f, cy - r * 0.34f, r * 0.17f, kText);
            } else {
                c->text(font_, std::to_string(i + 1), cx, cy + size * 0.29f, size * 0.82f, now ? kText : kTextDim, now,
                        Canvas::Align::Center);
            }
            float ly = y + line_h * 0.5f + size * 0.36f;
            for (const auto& l : lines) {
                c->text(font_, l, x + indent, ly, size, now || steps.active < 0 ? kText : kTextDim);
                ly += line_h;
            }
        }
        y += line_h * lines.size() + size * 0.5f;
    }
    if (!steps.note.empty()) {
        for (const auto& l : wrap(font_, steps.note, size * 0.86f, w - indent)) {
            if (c) c->text(font_, l, x + indent, y + size * 0.95f, size * 0.86f, kTextDim);
            y += line_h * 0.9f;
        }
    } else {
        y -= size * 0.5f;
    }
    return y - top;
}

std::vector<AppUi::HitBox> AppUi::draw_page(const PageView& v, std::vector<Dot>& anchors) {
    Canvas& c = page_canvas_;
    const float w = static_cast<float>(v.w), h = static_cast<float>(v.h);
    const bool wide = w >= 1.5f * h;
    const float s = std::clamp(std::min(w / (wide ? 1920.0f : 1180.0f), h / 1040.0f), 0.5f, 1.25f);
    const bool busy = v.page == Page::Connecting || v.page == Page::Applying ||
                      v.page == Page::WirelessConnecting || v.page == Page::MirrorConnecting;
    const bool cable = (v.page == Page::FactoryPaired && !v.on_cable) || v.page == Page::WaitingUsb ||
                       v.page == Page::WirelessNoPhone || v.page == Page::WirelessUnavailable ||
                       v.page == Page::MirrorWaiting;
    const bool air = v.page == Page::WaitingAny || v.page == Page::WaitingBluetooth || v.page == Page::WirelessPairing || v.page == Page::WirelessConnecting;
    const Color accent = v.page == Page::WaitingTrust || v.page == Page::FactoryPaired ? kAmber : v.page == Page::Failed ? kRed : kAccent;

    // Picture and text: stacked in the card, side by side when maximized.
    const float k = s * (wide ? 1.4f : 1.05f);
    const float pic_w = 520 * k, pic_h = 240 * k;
    const float title_size = (wide ? 56 : 46) * s, detail_size = (wide ? 29 : 27) * s;
    const float line_h = detail_size * 1.55f;
    const bool en = v.english;

    std::string title = tr(en, "连接 iPhone", "Connect iPhone"), detail, action;
    std::optional<Steps> steps;
    int action_index = 1;
    Hit action_id = Hit::PairWireless;
    std::string action2; // next to it, less prominent
    Hit action2_id = Hit::None;
    switch (v.page) {
        case Page::WaitingUsb:
            if (v.first_time) steps = cable_steps(en, 0);
            else detail = tr(en, "用数据线把手机插到车上的 USB 接口", "Plug your iPhone into the car's USB port");
            break;
        case Page::WaitingTrust:
            title = tr(en, "请在手机上点“信任”", "Tap “Trust” on iPhone");
            steps = cable_steps(en, 1);
            break;
        case Page::Connecting:
            title = tr(en, "正在连接", "Connecting");
            detail = tr(en, "画面会自动出现，请不要拔线", "CarPlay will appear automatically. Keep the cable connected.");
            break;
        case Page::Applying:
            title = tr(en, "正在应用新设置", "Applying settings");
            detail = tr(en, "画面会自动恢复，请稍等", "CarPlay will return shortly.");
            break;
        case Page::Failed:
            title = tr(en, "连接失败", "Connection failed");
            detail = tr(en, "解锁手机看看有没有提示；没有的话，把数据线重新插一次",
                        "Unlock your iPhone and check for prompts. If none, reconnect the cable.");
            break;
        case Page::WaitingAny:
            title = v.calling ? tr(en, "正在呼叫手机…", "Calling iPhone…") : tr(en, "等待 iPhone", "Waiting for iPhone");
            detail = tr(en, "打开手机蓝牙，会自动无线连接；也可以插数据线",
                        "Turn on Bluetooth to connect wirelessly, or plug in the cable.");
            action = tr(en, "立即连接", "Connect now");
            action_index = v.calling ? 0 : 1; // greyed out meanwhile
            action_id = Hit::ConnectWireless;
            break;
        case Page::WaitingBluetooth:
            title = tr(en, "等待蓝牙服务", "Waiting for Bluetooth");
            detail = tr(en, "车机刚唤醒时需要几秒，准备好后会自动连接；也可以插数据线",
                        "Bluetooth takes a few seconds after wake. It will connect automatically, or use the cable.");
            break;
        case Page::WirelessNoPhone:
            detail = tr(en, "插上数据线就能用；添加无线手机后，以后上车会自动连接",
                        "Use the cable now, or add a wireless iPhone for automatic connection.");
            action = tr(en, "添加无线手机", "Add wireless iPhone");
            break;
        case Page::WirelessPairing:
            title = v.pairing.passkey.empty() ? tr(en, "添加无线手机", "Add wireless iPhone")
                                              : std::string(tr(en, "配对码 ", "Pairing code ")) + v.pairing.passkey;
            if (v.pairing.issue == WirelessIssue::BluetoothStarting) {
                title = tr(en, "等待蓝牙服务", "Waiting for Bluetooth");
                detail = tr(en, "车机的蓝牙准备好后，就可以添加手机",
                            "You can add your iPhone once the car's Bluetooth is ready.");
            } else {
                steps = pairing_steps(en, v.pairing);
            }
            action = tr(en, "取消", "Cancel");
            action_index = 0;
            break;
        case Page::WirelessConnecting:
            title = tr(en, "正在无线连接", "Connecting wirelessly");
            detail = tr(en, "画面会自动出现；手机上如果有提示，请点允许",
                        "CarPlay will appear automatically. Approve any prompt on your iPhone.");
            break;
        case Page::WirelessUnavailable:
            switch (v.issue) {
                case WirelessIssue::WifiOff:
                    title = v.switching ? tr(en, "正在打开 Wi-Fi…", "Turning Wi-Fi on…")
                                        : tr(en, "请打开车机的 Wi-Fi", "Turn on car Wi-Fi");
                    detail = tr(en, "无线 CarPlay 需要打开 Wi-Fi，但不用连接任何网络。打开后会自动继续；也可以插数据线",
                                "Wireless CarPlay needs the car's Wi-Fi on, but no network connection. It will continue automatically, or use the cable.");
                    action = tr(en, "打开 Wi-Fi", "Turn on Wi-Fi");
                    action_index = v.switching ? 0 : 1;
                    action_id = Hit::SwitchWifiOn;
                    break;
                case WirelessIssue::PhoneForgot:
                    title = tr(en, "需要重新配对", "Pairing needed");
                    if (en) {
                        detail = "“" + font_.fit(display_name(v.phone), detail_size, 360 * s) +
                                 "” no longer has this car's pairing. Forget the car in iPhone Bluetooth (if listed), then pair again";
                    } else {
                        detail = "“" + font_.fit(display_name(v.phone), detail_size, 360 * s) +
                                 "”上已经没有这辆车的配对。先在 iPhone 的蓝牙里忽略这辆车（如果还在列表里），再点重新配对";
                    }
                    action = tr(en, "重新配对", "Pair again");
                    action2 = tr(en, "再试一次", "Try again");
                    action2_id = Hit::ConnectWireless;
                    break;
                case WirelessIssue::NotAllowed:
                    title = tr(en, "手机没有允许 CarPlay", "CarPlay not allowed");
                    detail = tr(en, "请在 iPhone 的“设置 → 通用 → CarPlay 车载”里允许这辆车；列表里没有的话，重新配对一次",
                                "Allow this car in Settings → General → CarPlay on your iPhone. If it is not listed, pair again.");
                    action = tr(en, "再试一次", "Try again");
                    action_id = Hit::ConnectWireless;
                    action2 = tr(en, "重新配对", "Pair again");
                    action2_id = Hit::PairWireless;
                    break;
                case WirelessIssue::Hotspot:
                    detail = tr(en, "车机没能创建无线热点。收起后再打开这里会重试；也可以插数据线",
                                "The car could not create a wireless hotspot. Reopen this screen to retry, or use the cable.");
                    break;
                case WirelessIssue::Bluetooth:
                    title = tr(en, "蓝牙服务没有响应", "Bluetooth not ready");
                    detail = tr(en, "恢复后会自动连接；也可以插数据线",
                                "It will reconnect when ready, or use the cable.");
                    break;
                default:
                    detail = tr(en, "无线暂时不可用，会自动重试；请先用数据线连接",
                                "Wireless is temporarily unavailable and will retry. Use the cable for now.");
                    break;
            }
            break;
        case Page::FactoryPaired: {
            const std::string phone = font_.fit(display_name(v.phone), detail_size, 360 * s);
            title = tr(en, "请先移除车机蓝牙配对", "Remove car pairing");
            steps = forget_steps(en, phone, font_.fit(v.car, detail_size, 360 * s), v.on_cable);
            if (en) {
                detail = "“" + phone + "” is still paired with the car's built-in Bluetooth, which may break call audio or wireless CarPlay";
            } else {
                detail = "“" + phone + "”还和车机自带的蓝牙配对着，可能让 CarPlay 通话没有声音，或无线连不上";
            }
            break;
        }
        case Page::MirrorWaiting:
            title = tr(en, "有线屏幕镜像（仅 P 挡）", "Wired mirroring (P)");
            detail = tr(en, "用数据线连接 iPhone，即可 60 帧全屏镜像手机画面与声音",
                        "Connect your iPhone by cable for 60 fps full-screen mirroring with sound.");
            action = tr(en, "返回 CarPlay", "Back to CarPlay");
            action_index = 0;
            action_id = Hit::ToggleMirror;
            break;
        case Page::MirrorConnecting:
            title = tr(en, "正在启动有线屏幕镜像", "Starting mirroring");
            detail = tr(en, "正在握手并拉取 60 帧音视频流，请保持手机解锁、不要拔线",
                        "Negotiating a 60 fps audio/video stream. Keep the iPhone unlocked and connected.");
            action = tr(en, "退出镜像", "Exit mirroring");
            action_index = 0;
            action_id = Hit::ToggleMirror;
            break;
    }
    if (!v.notice.empty()) detail = v.notice;

    const float text_w = wide ? w * 0.36f : std::min(w * 0.82f, 820 * s);
    const auto lines = detail.empty() ? std::vector<std::string>() : wrap(font_, detail, detail_size, text_w);
    float steps_w = 0; // as wide as its longest line, so that the block can be centred
    if (steps) {
        for (const auto& t : steps->text) steps_w = std::max(steps_w, font_.measure(t, detail_size));
        steps_w = std::min(text_w, std::max(steps_w, font_.measure(steps->note, detail_size * 0.86f)) + detail_size * 2.3f);
    }
    const float steps_h = steps ? draw_steps(nullptr, *steps, 0, 0, steps_w, detail_size) + 14 * s : 0;
    const float bh = std::max(68 * s, 52.0f), fs = std::max(27 * s, 21.0f);
    const float action_h = action.empty() ? 0 : bh + 34 * s;
    const float text_h = title_size * 1.25f + 14 * s + steps_h + line_h * lines.size() + action_h;

    float ox, oy, tx, ty;
    if (wide) {
        const float gap = 130 * s;
        float widest = std::max(steps_w, font_.measure(title, title_size, true));
        for (const auto& l : lines) widest = std::max(widest, font_.measure(l, detail_size));
        ox = (w - pic_w - gap - widest) / 2;
        oy = (h - pic_h) / 2;
        tx = ox + pic_w + gap;
        ty = (h - text_h) / 2;
    } else {
        const float gap = (steps ? 52 : 72) * s;
        ox = (w - pic_w) / 2;
        oy = (h - pic_h - gap - text_h) / 2;
        tx = w / 2;
        ty = oy + pic_h + gap;
    }

    c.backdrop(rgb(0x171923), rgb(0x0C0D13), ox + pic_w / 2, oy + pic_h / 2,
               std::max(pic_w, pic_h) * 0.95f, Color{accent.r, accent.g, accent.b, 0.20f});

    // Phone -- cable -- car screen, in a 520x240 design box.
    const auto X = [&](float x) { return ox + x * k; };
    const auto Y = [&](float y) { return oy + y * k; };
    const auto R = [&](float x, float y, float rw, float rh) { return RectF{X(x), Y(y), rw * k, rh * k}; };
    const Color frame = rgb(0xC6CAD6), idle = rgb(0x6A7080), glass = rgb(0x0D0F16);

    c.round_rect(R(0, 0, 118, 240), 26 * k, glass);
    c.round_rect_stroke(R(0, 0, 118, 240), 26 * k, 4 * k, frame);
    c.round_rect(R(41, 14, 36, 9), 5 * k, frame.alpha(0.55f));
    c.round_rect(R(272, 38, 248, 164), 20 * k, glass);
    c.round_rect_stroke(R(272, 38, 248, 164), 20 * k, 4 * k, frame);
    for (int i = 0; i < 8; ++i) {
        const float ax = 272 + 31 + (i % 4) * 50.0f, ay = 38 + 32 + (i / 4) * 58.0f;
        const Color tile = busy ? kAccent.alpha(i % 3 == 0 ? 0.95f : i % 3 == 1 ? 0.65f : 0.40f)
                                : kText.alpha(0.13f);
        c.round_rect(R(ax, ay, 36, 36), 10 * k, tile);
    }

    if (air) { // no cable: waves from the phone to the car
        if (!busy) {
            for (int i = 0; i < 3; ++i) {
                // Opaque, fading towards the background: overlapping line ends would show otherwise.
                const float fade = 0.92f - i * 0.25f;
                const Color wave{kAccent.r * fade + 0.13f * (1 - fade), kAccent.g * fade + 0.12f * (1 - fade),
                                 kAccent.b * fade + 0.20f * (1 - fade), 1};
                const float rad = 22.0f + i * 20, a0 = -0.75f, step = 1.5f / 12;
                for (int j = 0; j < 12; ++j) {
                    const float a = a0 + j * step, b = a + step;
                    c.line(X(140 + rad * std::cos(a)), Y(120 + rad * std::sin(a)), X(140 + rad * std::cos(b)),
                           Y(120 + rad * std::sin(b)), 6 * k, wave);
                }
            }
            anchors.push_back({X(140), Y(120), 26 * k, kAccent});
        }
    } else if (cable) {
        c.line(X(196), Y(120), X(270), Y(120), 6 * k, idle);
        c.round_rect(R(166, 107, 32, 26), 6 * k, frame);
        c.round_rect(R(152, 113, 14, 14), 3 * k, frame.alpha(0.6f));
        anchors.push_back({X(135), Y(120), 32 * k, kAccent});
    } else {
        c.line(X(150), Y(120), X(270), Y(120), 6 * k, busy ? kAccent.alpha(0.40f) : idle);
        c.round_rect(R(119, 107, 32, 26), 6 * k, frame);
    }

    if (v.page == Page::WaitingTrust) {
        c.round_rect(R(14, 76, 90, 92), 14 * k, rgb(0x2C303D));
        c.round_rect(R(30, 92, 58, 7), 3.5f * k, kText.alpha(0.75f));
        c.round_rect(R(38, 106, 42, 7), 3.5f * k, kText.alpha(0.35f));
        c.round_rect(R(26, 128, 66, 26), 13 * k, kAmber);
        anchors.push_back({X(59), Y(141), 56 * k, kAmber});
    } else {
        for (int i = 0; i < 9; ++i) {
            c.round_rect(R(22 + (i % 3) * 27.0f, 62 + (i / 3) * 30.0f, 20, 20), 6 * k,
                         busy ? kAccent.alpha(i % 2 ? 0.45f : 0.85f) : kText.alpha(0.13f));
        }
        c.round_rect(R(41, 220, 36, 5), 2.5f * k, frame.alpha(0.35f));
    }
    if (busy) {
        anchors.push_back({X(152), Y(120), 7 * k, rgb(0xE3DAFF)});
        anchors.push_back({X(268), Y(120), 7 * k, rgb(0xE3DAFF)});
    }
    if (v.page == Page::Failed) {
        c.circle(X(211), Y(120), 25 * k, rgb(0x14161F));
        c.circle(X(211), Y(120), 20 * k, kRed);
        c.line(X(211), Y(110), X(211), Y(122), 4.5f * k, kText);
        c.circle(X(211), Y(130), 2.6f * k, kText);
    }

    const auto align = wide ? Canvas::Align::Left : Canvas::Align::Center;
    c.text(font_, title, tx, ty + title_size, title_size, kText, true, align);
    float y = ty + title_size * 1.25f + 14 * s;
    if (steps) {
        draw_steps(&c, *steps, wide ? tx : tx - steps_w / 2, y + 7 * s, steps_w, detail_size);
        y += steps_h;
    }
    for (const auto& l : lines) {
        c.text(font_, l, tx, y + detail_size * 1.1f, detail_size, kTextDim, false, align);
        y += line_h;
    }

    std::vector<HitBox> buttons;
    if (!action.empty()) {
        const float bw = font_.measure(action, fs) + bh * 1.1f;
        const float bw2 = action2.empty() ? 0 : font_.measure(action2, fs) + bh * 1.1f, between = action2.empty() ? 0 : 20 * s;
        const RectF b{wide ? tx : tx - (bw + between + bw2) / 2, y + 34 * s, bw, bh};
        if (action_index == 1) c.round_rect(b, bh / 2, kAccentFrom, kAccentTo);
        else c.round_rect(b, bh / 2, rgb(0x262935));
        c.text(font_, action, b.cx(), b.cy() + fs * 0.36f, fs, kText, false, Canvas::Align::Center);
        buttons.push_back({b, action_id,
                           (action_id == Hit::PairWireless || action_id == Hit::ToggleMirror) ? action_index : 0,
                           false});
        if (!action2.empty()) {
            const RectF b2{b.right() + between, b.y, bw2, bh};
            c.round_rect(b2, bh / 2, rgb(0x262935));
            c.text(font_, action2, b2.cx(), b2.cy() + fs * 0.36f, fs, kText, false, Canvas::Align::Center);
            buttons.push_back({b2, action2_id, action2_id == Hit::PairWireless ? 1 : 0, false});
        }
    }
    const float icon = fs, pad = bh * 0.42f, gap = fs * 0.5f;
    const char* settings_label = tr(en, "设置", "Settings");
    const float bw = pad * 2 + icon + gap + font_.measure(settings_label, fs);
    const RectF btn{w - bw - 32 * s, 32 * s, bw, bh};
    const Color fill = rgb(0x262935);
    c.round_rect(btn, bh / 2, fill);
    c.round_rect_stroke(btn, bh / 2, 1.5f, kText.alpha(0.10f));
    draw_sliders_icon(c, btn.x + pad + icon / 2, btn.cy(), icon, kText, fill);
    c.text(font_, settings_label, btn.x + pad + icon + gap, btn.cy() + fs * 0.36f, fs, kText);
    buttons.insert(buttons.begin(), {btn, Hit::OpenSettings, 0, false});
    return buttons;
}

void AppUi::animate_dots(Page page, uint64_t now, std::vector<Dot>& out) const {
    if (dot_anchors_.empty()) return;
    const float t = static_cast<float>(now % 1800) / 1800.0f;
    if ((page == Page::Connecting || page == Page::Applying ||
         page == Page::WirelessConnecting || page == Page::MirrorConnecting) && dot_anchors_.size() >= 2) {
        const Dot &a = dot_anchors_[0], &b = dot_anchors_[1];
        for (int i = 0; i < 3; ++i) {
            const float p = std::fmod(t + i / 3.0f, 1.0f);
            Dot d = a;
            d.x = a.x + (b.x - a.x) * p;
            d.color.a = std::sin(p * 3.14159f);
            out.push_back(d);
        }
        return;
    }
    // A ripple around the spot that needs the user's hand.
    Dot d = dot_anchors_[0];
    d.ring = d.radius * 0.14f;
    d.radius *= 0.25f + 0.75f * ease_out(t);
    d.color.a = 0.9f * (1.0f - t);
    out.push_back(d);
}

AppUi::PanelLayout AppUi::draw_panel(const PanelView& v) {
    PanelLayout out;
    std::vector<HitBox>& hits = out.hits;
    RectF& body = out.body;
    Canvas& c = panel_canvas_;
    const float w = static_cast<float>(v.w), h = static_cast<float>(v.h);
    const float u = std::clamp(h / 1000.0f, 0.85f, 1.0f);
    const float pad = 30 * u, inner = w - 2 * pad;
    const bool en = v.draft.english;
    const auto pressed = [&](Hit id, int index) { return v.pressed == id && v.pressed_index == index; };

    c.reset_clip();
    c.clear();
    c.round_rect({0, 0, w, h}, 34 * u, kPanel);
    c.round_rect_stroke({0, 0, w, h}, 34 * u, 1.5f, kText.alpha(0.09f));

    // Header
    const float head_h = 104 * u;
    c.text(font_, tr(en, "投屏设置", "CarPlay Settings"), pad, head_h / 2 + 13 * u, 35 * u, kText, true);
    const RectF done{w - pad - 104 * u, (head_h - 60 * u) / 2, 104 * u, 60 * u};
    c.round_rect(done, done.h / 2, pressed(Hit::Done, 0) ? kTilePressed : kTile);
    c.text(font_, tr(en, "完成", "Done"), done.cx(), done.cy() + 9 * u, 25 * u, kText, false, Canvas::Align::Center);
    hits.push_back({done.inset(-10 * u), Hit::Done, 0, false});

    // Footer
    const float foot_h = 158 * u;
    const RectF apply{pad, h - pad - 78 * u, inner, 78 * u};
    c.line(0, h - foot_h, w, h - foot_h, 1.5f, kLine);
    if (v.can_apply) {
        const float dim = pressed(Hit::Apply, 0) ? 0.80f : 1.0f;
        c.round_rect(apply, 22 * u, {kAccentFrom.r * dim, kAccentFrom.g * dim, kAccentFrom.b * dim, 1},
                     {kAccentTo.r * dim, kAccentTo.g * dim, kAccentTo.b * dim, 1});
    } else {
        c.round_rect(apply, 22 * u, kTile);
    }
    c.text(font_, tr(en, "保存并应用", "Save & Apply"), apply.cx(), apply.cy() + 10 * u, 28 * u,
           v.can_apply ? kText : kText.alpha(0.35f), v.can_apply, Canvas::Align::Center);
    hits.push_back({apply, Hit::Apply, 0, false});
    c.text(font_, v.hint, w / 2, h - foot_h + 34 * u, 20 * u, kTextDim, false, Canvas::Align::Center);

    // Body
    body = {0, head_h, w, h - head_h - foot_h - 1};
    c.set_clip(body);
    const float top = body.y - v.scroll;
    float y = top + 2 * u;

    const auto section = [&](const char* title) {
        c.text(font_, title, pad, y + 25 * u, 21 * u, kTextDim);
        y += 40 * u;
    };
    const auto tile = [&](const RectF& r, bool selected, Hit id, int index) {
        c.round_rect(r, 18 * u, pressed(id, index) ? kTilePressed : kTile);
        if (selected) {
            c.round_rect(r, 18 * u, kAccentTo.alpha(0.42f));
            c.round_rect_stroke(r, 18 * u, 2.5f * u, kAccent);
        }
        hits.push_back({r, id, index, true});
    };

    const auto pair = [&](float x, float width, bool inset, Hit id, const int (&values)[2], bool first_on,
                          const char* const (&names)[2], const char* const (&notes)[2]) {
        const float k = (inset ? 0.93f : 1.0f) * u, gap = 12 * k, tw = (width - gap) / 2;
        for (int i = 0; i < 2; ++i) {
            const bool on = first_on == (i == 0);
            const RectF r{x + i * (tw + gap), y, tw, 88 * k};
            c.round_rect(r, 18 * k, pressed(id, values[i]) ? kTilePressed : inset ? kTileInset : kTile);
            if (on) {
                c.round_rect(r, 18 * k, kAccentTo.alpha(0.42f));
                c.round_rect_stroke(r, 18 * k, 2.5f * u, kAccent);
            } else if (inset) {
                c.round_rect_stroke(r, 18 * k, 1.2f * u, kText.alpha(0.08f));
            }
            hits.push_back({r, id, values[i], true});
            c.text(font_, names[i], r.cx(), r.y + 39 * k, 26 * k, kText, false, Canvas::Align::Center);
            c.text(font_, notes[i], r.cx(), r.y + 69 * k, 18 * k, on ? kText.alpha(0.75f) : kTextDim, false,
                   Canvas::Align::Center);
        }
        y += 88 * k;
    };
    section(tr(en, "界面语言", "Language"));
    {
        const char* names[] = {"中文", "English"};
        const char* notes[] = {tr(en, "简体中文", "Simplified Chinese"), "English"};
        pair(pad, inner, false, Hit::Language, {0, 1}, !v.draft.english, names, notes);
    }
    y += 24 * u;

    section(tr(en, "连接方式", "Connection"));
    {
        const char* names[] = {tr(en, "仅有线", "Wired only"), tr(en, "优先有线", "Prefer wired")};
        const char* notes[] = {tr(en, "插数据线才连接", "Cable only"), tr(en, "没插线时自动无线", "Wireless when unplugged")};
        pair(pad, inner, false, Hit::Connection, {0, 1}, v.draft.connection == ConnectionMode::WiredOnly, names, notes);
    }
    y += 12 * u;
    const auto arrow = [&](float right, float cy, bool open) {
        const float ax = right - 34 * u, d = (open ? -5 : 5) * u;
        c.line(ax - 9 * u, cy - d, ax, cy + d, 3 * u, kTextDim);
        c.line(ax, cy + d, ax + 9 * u, cy - d, 3 * u, kTextDim);
    };
    // While wireless is on, phones are added here: right below the choice, with the guide.
    const bool pairing = v.wireless.phase == WirelessPhase::Pairing;
    if (v.wireless.phase != WirelessPhase::Off && v.session != LinkKind::Wireless) {
        const Steps steps = pairing_steps(en, v.wireless);
        const bool guide = pairing || v.guide_open;
        const float steps_w = inner - 44 * u;
        const RectF r{pad, y, inner, 72 * u + (guide ? draw_steps(nullptr, steps, 0, 0, steps_w, 21 * u) + 22 * u : 0)};
        const float bw = 92 * u;
        const RectF b{r.right() - bw - 16 * u, r.y + 9 * u, bw, 54 * u};
        c.round_rect(r, 18 * u, kTile);
        if (guide) c.round_rect_stroke(r, 18 * u, 2.5f * u, kAccent);
        const bool down = pressed(Hit::PairWireless, pairing ? 0 : 1);
        if (!pairing && v.guide_open) c.round_rect(b, b.h / 2, down ? kAccentTo : kAccentFrom, kAccentTo);
        else c.round_rect(b, b.h / 2, down ? rgb(0x4A4F62) : rgb(0x3A3E4E));
        c.text(font_, pairing ? tr(en, "取消", "Cancel") : v.guide_open ? tr(en, "开始", "Start") : tr(en, "添加", "Add"),
               b.cx(), b.cy() + 8 * u, 22 * u, kText, false,
               Canvas::Align::Center);
        hits.push_back({{b.x - 12 * u, r.y, b.w + 28 * u, 72 * u}, Hit::PairWireless, pairing ? 0 : 1, true});
        // The phone on the cable is the one most likely meant.
        const bool this_phone = v.session == LinkKind::Wired &&
                                std::any_of(v.phones.begin(), v.phones.end(), [&](const PairedPhone& p) {
                                    return p.wired_id == v.wired_in_use && p.wireless_id.empty();
                                });
        const std::string pair_label =
            pairing ? (v.wireless.issue == WirelessIssue::BluetoothStarting
                           ? std::string(tr(en, "等待蓝牙服务…", "Waiting for Bluetooth…"))
                           : v.wireless.passkey.empty()
                                 ? std::string(tr(en, "正在等待手机…", "Waiting for iPhone…"))
                                 : std::string(tr(en, "配对码 ", "Pairing code ")) + v.wireless.passkey)
                    : this_phone ? std::string(tr(en, "让这台手机也能无线连接", "Add this iPhone wirelessly"))
                                 : std::string(tr(en, "添加无线手机", "Add wireless iPhone"));
        c.text(font_, pair_label,
               r.x + 22 * u, r.y + 44 * u, 24 * u, kText);
        if (guide) draw_steps(&c, steps, r.x + 22 * u, r.y + 74 * u, steps_w, 21 * u);
        y = r.bottom();
    } else if (v.draft.connection == ConnectionMode::PreferWired && v.session != LinkKind::Wireless) {
        c.text(font_, tr(en, "保存后，可以在这里添加无线手机", "Save, then add a wireless iPhone here"),
               pad, y + 20 * u, 20 * u, kTextDim);
        y += 26 * u;
    }
    y += 24 * u;

    section(tr(en, "显示大小", "Display size"));
    {
        static const char* const kNamesZh[kDisplaySizeLevels] = {"最大", "较大", "适中", "较小", "最小"};
        static const char* const kNamesEn[kDisplaySizeLevels] = {"Largest", "Larger", "Default", "Smaller", "Smallest"};
        const char* const* names = en ? kNamesEn : kNamesZh;
        const float gap = 10 * u, tw = (inner - gap * (kDisplaySizeLevels - 1)) / kDisplaySizeLevels;
        for (int i = 0; i < kDisplaySizeLevels; ++i) {
            const bool on = v.draft.size_level == i + 1;
            const RectF r{pad + i * (tw + gap), y, tw, 112 * u};
            tile(r, on, Hit::Size, i + 1);
            const float g = (44 - i * 7) * u;
            c.round_rect({r.cx() - g / 2, r.y + 42 * u - g / 2, g, g}, g * 0.26f, on ? kText : kText.alpha(0.42f));
            c.text(font_, names[i], r.cx(), r.bottom() - 17 * u, 20 * u, on ? kText : kTextDim, false,
                   Canvas::Align::Center);
        }
        y += (112 + 24) * u;
    }

    // Layout and wired-mirroring controls are intentionally not exposed on this firmware:
    // fullscreen triggers QtCar drive-rail power off, and mirroring is not needed here.

    const auto fold_card = [&](const char* title, bool open, float open_h, const std::string& summary,
                               const Color& summary_color, Hit id) {
        const RectF r{pad, y, inner, 72 * u + (open ? open_h : 0)};
        const RectF head{pad, y, inner, 72 * u};
        c.round_rect(r, 18 * u, kTile);
        if (pressed(id, 0)) c.round_rect(head, 18 * u, kTilePressed);
        c.text(font_, title, r.x + 22 * u, head.cy() + 8 * u, 24 * u, kText);
        if (!open) {
            c.text(font_, summary, r.right() - 62 * u, head.cy() + 7 * u, 21 * u, summary_color, false,
                   Canvas::Align::Right);
        }
        arrow(r.right(), head.cy(), open);
        hits.push_back({head, id, 0, true});
        return r;
    };
    section(tr(en, "画面帧率", "Frame rate"));
    {
        const char* names[] = {tr(en, "60 帧", "60 fps"), tr(en, "30 帧", "30 fps")};
        const char* notes[] = {tr(en, "更流畅", "Smoother"), tr(en, "更省资源", "Lower CPU")};
        pair(pad, inner, false, Hit::Fps, {60, 30}, v.draft.fps == 60, names, notes);
    }
    y += 24 * u;
    section(tr(en, "视频编码", "Video codec"));
    {
        const char* names[] = {"H.264", "H.265"};
        const char* notes[] = {tr(en, "推荐", "Recommended"), tr(en, "实验", "Experimental")};
        pair(pad, inner, false, Hit::Codec, {0, 1}, !v.draft.hevc, names, notes);
    }
    y += 24 * u;

    section(tr(en, "已配对手机", "Paired iPhones"));
    if (v.phones.empty()) {
        const RectF r{pad, y, inner, 72 * u};
        c.round_rect(r, 18 * u, kTile);
        c.text(font_, tr(en, "还没有配对过手机", "No paired iPhones yet"), r.x + 22 * u, r.cy() + 8 * u, 23 * u, kTextDim);
        y += 72 * u;
    }
    for (size_t i = 0; i < v.phones.size(); ++i) {
        const PairedPhone& p = v.phones[i];
        const int index = static_cast<int>(i);
        const bool wired = !p.wired_id.empty(), wireless = !p.wireless_id.empty();
        const bool open = phone_key(p) == v.expanded;
        const bool wired_used = wired && p.wired_id == v.wired_in_use;
        const bool wireless_used = wireless && p.wireless_id == v.wireless_in_use;
        const bool running = (v.session == LinkKind::Wired && wired_used) ||
                             (v.session == LinkKind::Wireless && wireless_used);

        // What can be forgotten, and what to say about it.
        struct Button { Hit id; const char* label; };
        std::vector<Button> buttons;
        const Forgettable can = forgettable(p, v.wired_in_use, v.wireless_in_use);
        if (can.wired) buttons.push_back({Hit::ForgetWired, wireless ? tr(en, "仅忘记有线", "Wired only") : tr(en, "忘记", "Forget")});
        if (can.wireless) buttons.push_back({Hit::ForgetWireless, wired ? tr(en, "仅忘记无线", "Wireless only") : tr(en, "忘记", "Forget")});
        if (can.wired && can.wireless) buttons.push_back({Hit::ForgetAll, tr(en, "全部忘记", "Forget all")});
        // Always one line below the buttons: they must not move away under a finger that taps twice.
        std::string note = tr(en, "忘记后，要重新配对才能再连接", "Re-pair before connecting again");
        if (open && v.confirm == Hit::ForgetWired) {
            note = tr(en, "再点一次确认。以后插线要重新点“信任”", "Tap again. Wired will need Trust again");
        } else if (open && v.confirm == Hit::ForgetWireless) {
            note = tr(en, "再点一次确认。以后要重新添加无线", "Tap again. Wireless must be re-added");
        } else if (open && v.confirm == Hit::ForgetAll) {
            note = tr(en, "再点一次确认。有线和无线都要重新配对", "Tap again. Re-pair both links");
        } else if (wired_used) {
            note = wireless && can.wireless ? tr(en, "正插着数据线，拔线后才能忘记有线", "Unplug the cable before forgetting wired")
                                            : tr(en, "正插着数据线，拔线后才能忘记", "Unplug the cable before forgetting");
        } else if (wireless_used) {
            note = wired ? tr(en, "正在无线连接，断开后才能忘记无线", "Disconnect wireless before forgetting it")
                         : tr(en, "正在无线连接，断开后才能忘记", "Disconnect wireless before forgetting");
        }

        const float head_h = 84 * u, line = 28 * u, button_h = 60 * u;
        const auto lines = open ? wrap(font_, note, 19 * u, inner - 44 * u) : std::vector<std::string>();
        const float note_h = line * lines.size(), between = !lines.empty() && !buttons.empty() ? 8 * u : 0;
        const float open_h = note_h + between + (buttons.empty() ? 0 : button_h) + 18 * u;
        const RectF r{pad, y, inner, head_h + (open ? open_h : 0)}, head{pad, y, inner, head_h};
        c.round_rect(r, 18 * u, kTile);
        if (pressed(Hit::TogglePhone, index)) c.round_rect(head, 18 * u, kTilePressed);
        hits.push_back({head, Hit::TogglePhone, index, true});
        arrow(r.right(), head.cy(), open);
        float right = r.right() - 62 * u;
        if (running) {
            const char* in_use = tr(en, "正在使用", "In use");
            c.text(font_, in_use, right, head.cy() + 7 * u, 20 * u, kAccent, false, Canvas::Align::Right);
            right -= font_.measure(in_use, 20 * u) + 14 * u;
        }
        c.text(font_, font_.fit(display_name(p.name), 25 * u, right - r.x - 22 * u), r.x + 22 * u, r.y + 38 * u, 25 * u, kText);
        std::string links = wired && wireless ? tr(en, "数据线 · 无线", "Cable · Wireless")
                                                : wired ? tr(en, "数据线", "Cable") : tr(en, "无线", "Wireless");
        if (p.name.empty()) links += tr(en, " · 连接一次后显示名称", " · Name after first connection");
        c.text(font_, links, r.x + 22 * u, r.y + 67 * u, 18 * u, kTextDim);
        if (open) {
            float ly = r.y + head_h;
            const float gap = 10 * u, n = static_cast<float>(buttons.size());
            const float bw = (inner - 44 * u - gap * (n - 1)) / std::max(n, 1.0f);
            for (size_t k = 0; k < buttons.size(); ++k) {
                const RectF b{r.x + 22 * u + k * (bw + gap), ly, bw, button_h};
                const bool confirm = v.confirm == buttons[k].id;
                c.round_rect(b, 16 * u, confirm ? kRed : pressed(buttons[k].id, index) ? rgb(0x4A4F62) : rgb(0x3A3E4E));
                c.text(font_, confirm ? tr(en, "确认忘记", "Confirm forget") : buttons[k].label,
                       b.cx(), b.cy() + 8 * u, 21 * u, kText, false,
                       Canvas::Align::Center);
                hits.push_back({b, buttons[k].id, index, true});
            }
            ly += (buttons.empty() ? 0 : button_h) + between;
            for (const auto& l : lines) {
                c.text(font_, l, r.x + 22 * u, ly + 19 * u, 19 * u, v.confirm != Hit::None ? kText : kTextDim);
                ly += line;
            }
            out.phone_bottom = r.bottom() + 10 * u;
        }
        y = r.bottom() + 10 * u;
    }
    y += 14 * u;

    {
        const Settings def;
        const bool custom = v.draft.bg_render != def.bg_render || v.draft.media_panel != def.media_panel ||
                            v.draft.reverse_restore != def.reverse_restore;
        const float label_h = 38 * u, gap = 18 * u;
        const RectF r = fold_card(tr(en, "高级设置", "Advanced"), v.advanced_open, 3 * (label_h + 88 * 0.93f * u + gap) + 4 * u,
                                  custom ? tr(en, "已自定义", "Customized") : tr(en, "默认", "Default"),
                                  custom ? kAccent : kTextDim, Hit::ToggleAdvanced);
        if (v.advanced_open) {
            const float x = r.x + 22 * u, width = r.w - 44 * u;
            y += 72 * u;
            const auto option = [&](const char* title, Hit id, const int (&values)[2], bool first_on,
                                    const char* const (&names)[2], const char* const (&notes)[2]) {
                c.text(font_, title, x, y + 24 * u, 19 * u, kTextDim);
                y += label_h;
                pair(x, width, true, id, values, first_on, names, notes);
                y += gap;
            };
            const char* rev_names[] = {tr(en, "自动恢复", "Reopen"), tr(en, "不恢复", "Stay closed")};
            const char* rev_notes[] = {tr(en, "回到 D 挡后打开", "Once back in Drive"), tr(en, "要自己点图标", "Tap the icon yourself")};
            option(tr(en, "倒车之后", "After reversing"), Hit::ReverseRestore, {1, 0}, v.draft.reverse_restore, rev_names, rev_notes);
            const char* bg_names[] = {tr(en, "暂停刷新", "Pause"), tr(en, "保持刷新", "Keep refreshing")};
            const char* bg_notes[] = {tr(en, "推荐", "Recommended"), tr(en, "展开即最新", "Instant when opened")};
            option(tr(en, "收起后的画面", "When minimized"), Hit::BgRender, {0, 1}, !v.draft.bg_render, bg_names, bg_notes);
            const char* media_names[] = {tr(en, "接管车机媒体", "Take over car media"), tr(en, "同时播放", "Play alongside")};
            const char* media_notes[] = {tr(en, "会暂停车机音乐", "Pauses car music"), tr(en, "方向盘不控制手机", "Keys stay on car media")};
            option(tr(en, "手机音乐播放时", "iPhone music playback"), Hit::MediaPanel, {1, 0}, v.draft.media_panel,
                   media_names, media_notes);
        }
        y = out.advanced_bottom = r.bottom() + 14 * u;
    }

    {
        const float row = 44 * u;
        const RectF r = fold_card(tr(en, "连接状态", "Connection status"), v.status_open, row * v.status.size() + 12 * u, v.status[0].second,
                                  kTextDim, Hit::ToggleStatus);
        if (v.status_open) {
            float ry = r.y + 72 * u;
            for (const auto& kv : v.status) {
                c.text(font_, kv.first, r.x + 22 * u, ry + 28 * u, 21 * u, kTextDim);
                c.text(font_, font_.fit(kv.second, 21 * u, inner * 0.62f), r.right() - 22 * u, ry + 28 * u,
                       21 * u, kText, false, Canvas::Align::Right);
                ry += row;
            }
        }
        y = r.bottom() + 18 * u;
    }
    out.content_h = y - top;
    const float content_h = out.content_h;

    if (content_h > body.h + 1) {
        const float track = body.h - 12, bar = std::max(48.0f, track * body.h / content_h);
        const float pos = v.scroll / (content_h - body.h) * (track - bar);
        c.round_rect({w - 11 * u, body.y + 6 + pos, 5 * u, bar}, 2.5f * u, kText.alpha(0.25f));
    }
    c.reset_clip();
    return out;
}

} // namespace carplay
