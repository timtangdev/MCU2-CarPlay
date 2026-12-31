#pragma once

#include "airplay/hid.h"
#include "common/link_phase.h"
#include "config/phone_book.h"
#include "config/settings.h"
#include "ui/canvas.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace carplay {

enum class ApplyResult { Failed, Saved, Applied, Restarting };

struct UiActions {
    // Persist the settings and, if a phone is connected, reconnect it with them.
    std::function<ApplyResult(const Settings&)> apply;
    // Empty = keep that pairing.
    std::function<void(const std::string& wired_id, const std::string& wireless_id)> forget_phone;
    // Make the car visible to a new wireless phone, or stop that.
    std::function<void(bool on)> pair_wireless;
    // Call the paired phone now. call_unanswered() if it does not answer.
    std::function<void()> connect_wireless;
    // Switch the car's Wi-Fi on. wifi_stays_off() if that does not work.
    std::function<void()> switch_wifi_on;
    // Start or stop P-gear USB QuickTime wired screen mirroring.
    std::function<void(bool on)> set_usb_mirror;
};

// Waiting page and settings drawer: state, layout, touch handling and drawing (into memory;
// UiCompositor puts the result on screen). State setters and on_touch may be called from any
// thread; prepare() belongs to the render thread.
class AppUi {
public:
    enum class MirrorState { Off, WaitingUsb, Connecting, Streaming };

    enum class Page {
        WaitingUsb, WaitingTrust, Connecting, Applying, Failed,
        WaitingAny,         // the cable or the paired phone over the air, whichever comes first
        WaitingBluetooth,   // the car's Bluetooth service is not ready yet
        WirelessNoPhone,    // wireless is on, but there is no phone for it yet
        WirelessPairing,
        WirelessConnecting,
        WirelessUnavailable,
        FactoryPaired,      // the phone has to be removed from the car's own Bluetooth first
        MirrorWaiting,      // USB wired screen mirroring waiting for cable
        MirrorConnecting,   // USB wired screen mirroring negotiating QuickTime Valeria stream
    };
    enum class Hit {
        None, OpenSettings, Done, Language, Connection, Size, Layout, Fps, Codec, PairWireless, ConnectWireless, SwitchWifiOn, TogglePhone,
        ForgetWired, ForgetWireless, ForgetAll, // index = phone
        ToggleAdvanced, ReverseRestore, BgRender, MediaPanel, ToggleStatus, Apply, CloseNote, QuickCard, ToggleMirror
    };

    struct HitBox {
        RectF rect;
        Hit id = Hit::None;
        int index = 0;
        bool scrolls = false; // moves with the drawer's content
    };

    struct Dot {
        float x = 0, y = 0, radius = 0;
        Color color;
        float ring = 0;    // stroke width; 0 = filled
        float stretch = 0; // half length added to the left and right: a pill instead of a circle
    };

    // What to put on screen this frame, bottom to top. Canvases stay valid until the next call.
    struct Frame {
        const Canvas* page = nullptr; // full window, opaque; null while video is showing
        bool page_changed = false;
        Page page_kind = Page::WaitingUsb;
        std::vector<Dot> dots; // animated accents and press feedback on the page, window pixels
        float dim = 0;         // black veil over everything left of/behind the drawer
        const Canvas* panel = nullptr;
        bool panel_changed = false;
        RectF panel_rect; // window pixels, includes the slide animation
        const Canvas* alert = nullptr; // a message on top of everything, also of CarPlay
        bool alert_changed = false;
        RectF alert_rect;
        const Canvas* quick = nullptr; // fullscreen-only "card" shortcut over CarPlay
        bool quick_changed = false;
        RectF quick_rect;
    };

    AppUi(std::string font_path, UiActions actions);

    void set_saved_settings(const Settings& s);
    void set_phase(LinkPhase p); // the cable
    void set_blocked_phone(std::string name); // whom LinkPhase::Blocked is about
    void set_car_name(std::string name);      // what phones list the car as, for the same page
    void set_wireless(const WirelessStatus& s);
    // The ids of the pairings in use right now: the phone on the cable, and the one connected (or
    // being connected) over the air. Those cannot be forgotten.
    void set_phones(std::vector<PairedPhone> phones, std::string wired_in_use, std::string wireless_in_use = "");
    void set_session(bool active, const std::string& phone_name, int fps, LinkKind link = LinkKind::Wired);
    void set_video_info(const std::string& codec);
    void set_in_call(bool in_call);
    void set_mirror_state(MirrorState st);
    // How a landscape phone picture is shown: Fill covers the whole window, Video fits the 16:9 middle
    // (phones put black bars beside a video), Whole shows everything. Portrait is always shown whole.
    enum class MirrorZoom { Fill, Video, Whole };
    MirrorZoom mirror_zoom() const { return mirror_zoom_.load(); }
    void set_mirror_landscape(bool on) { mirror_landscape_.store(on); }
    void call_unanswered(); // after UiActions::connect_wireless
    void wifi_stays_off();  // after UiActions::switch_wifi_on
    void show_notice(std::string text); // for a moment, at the foot of the drawer
    void show_alert(std::string text);  // for some seconds, on top of whatever is showing
    // CarPlay shares a 2.4 GHz channel with the car's Wi-Fi: says so until the user closes it or it is
    // over. Another number = another time, to be shown again; 0 = not (any more).
    void set_slow_wifi(int time);

    void open_panel();
    void close_panel();
    bool english() const;
    // True while touches belong to our UI instead of the phone.
    bool wants_touch() const;
    // A touch that begins here is for the message on top of the picture, wherever it goes then.
    bool on_note(const HidTouchContact& c) const;
    // True while an alert has to be on screen, also over a CarPlay picture that does not change.
    bool has_alert(uint64_t now_ms) const;
    // Contacts in view-area pixels, as produced by TouchInput. Empty = gesture cancelled.
    void on_touch(const std::vector<HidTouchContact>& contacts);

    Frame prepare(int win_w, int win_h, bool has_video, uint64_t now_ms);

    std::vector<HitBox> hit_boxes_for_test() const; // window pixels

private:
    struct PageView {
        int w = 0, h = 0;
        Page page = Page::WaitingUsb;
        WirelessStatus pairing;  // only filled in for WirelessPairing
        bool first_time = false; // no phone has been connected by cable yet: explain it
        std::string notice;
        std::string phone, car;  // FactoryPaired
        bool on_cable = false;   // FactoryPaired: it is the one on the cable
        WirelessIssue issue = WirelessIssue::None; // WirelessUnavailable
        bool calling = false;    // WaitingAny: the user asked for it
        bool switching = false;  // WirelessUnavailable, WifiOff: so did they
        bool english = false;
        bool operator==(const PageView& o) const {
            return w == o.w && h == o.h && page == o.page && pairing == o.pairing &&
                   first_time == o.first_time && notice == o.notice && phone == o.phone && car == o.car &&
                   on_cable == o.on_cable && calling == o.calling && switching == o.switching &&
                   english == o.english && issue == o.issue;
        }
    };
    struct PanelView {
        int w = 0, h = 0;
        Settings draft;
        std::vector<PairedPhone> phones;
        std::string wired_in_use, wireless_in_use;
        std::string expanded; // key of the opened phone
        Hit confirm = Hit::None; // which of its buttons was tapped once
        bool guide_open = false;
        WirelessStatus wireless;
        LinkKind session = LinkKind::None;
        Hit pressed = Hit::None;
        int pressed_index = 0;
        int scroll = 0;
        bool advanced_open = false;
        bool status_open = false;
        bool can_apply = false;
        bool mirror_on = false;
        std::string hint;
        std::vector<std::pair<std::string, std::string>> status;
        bool operator==(const PanelView& o) const {
            return w == o.w && h == o.h && draft == o.draft && phones == o.phones &&
                   wireless == o.wireless && session == o.session && guide_open == o.guide_open &&
                   wired_in_use == o.wired_in_use && wireless_in_use == o.wireless_in_use &&
                   expanded == o.expanded && confirm == o.confirm &&
                   pressed == o.pressed && pressed_index == o.pressed_index &&
                   scroll == o.scroll && advanced_open == o.advanced_open &&
                   status_open == o.status_open && can_apply == o.can_apply &&
                   mirror_on == o.mirror_on &&
                   hint == o.hint && status == o.status;
        }
    };

    Page current_page_locked(uint64_t now) const;
    PanelView panel_view_locked(int w, int h, uint64_t now) const;
    std::string hint_locked(uint64_t now) const;
    bool interrupts_locked() const; // applying the draft breaks off what is running
    bool phone_connected_locked() const { return !wired_in_use_.empty() || !wireless_in_use_.empty(); }
    void press_locked(float x, float y);
    void move_locked(float x, float y);
    const HitBox* find_hit_locked(float x, float y) const;
    void close_locked();

    struct PanelLayout {
        std::vector<HitBox> hits;
        RectF body;
        float content_h = 0;
        float phone_bottom = 0, advanced_bottom = 0; // of the opened cards
    };
    // A numbered guide; `active` is the step to do now, earlier ones are ticked off.
    struct Steps {
        std::vector<std::string> text;
        int active = 0;
        std::string note;
    };
    static Steps cable_steps(bool english, int active);
    static Steps pairing_steps(bool english, const WirelessStatus& s);
    static Steps forget_steps(bool english, const std::string& phone, const std::string& car, bool on_cable);
    void draw_alert(const std::string& text, bool button, int win_w, int win_h, bool english);
    bool shows_note_locked(uint64_t now) const { return slow_wifi_ != 0 && slow_wifi_ != slow_wifi_closed_ && now >= alert_until_; }
    float draw_steps(Canvas* c, const Steps& steps, float x, float y, float w, float size); // returns the height
    std::vector<HitBox> draw_page(const PageView& v, std::vector<Dot>& anchors); // returns the buttons
    PanelLayout draw_panel(const PanelView& v);
    void animate_dots(Page page, uint64_t now, std::vector<Dot>& out) const;

    Font font_; // render thread only
    UiActions actions_;

    mutable std::mutex mu_;
    // Model
    Settings saved_;
    Settings draft_;
    LinkPhase phase_ = LinkPhase::WaitingUsb;
    WirelessStatus wireless_;
    uint64_t phase_since_ = 0;
    std::string blocked_phone_;
    std::string car_name_;
    std::string alert_;
    uint64_t alert_until_ = 0;
    int slow_wifi_ = 0, slow_wifi_closed_ = 0;
    RectF note_rect_; // on screen now, window pixels; w = 0: none
    bool calling_ = false; // the user wants the phone called and has not heard back
    uint64_t calling_until_ = 0;
    uint64_t switching_until_ = 0; // the car's Wi-Fi is being switched on
    std::vector<PairedPhone> phones_;
    std::string wired_in_use_, wireless_in_use_;
    bool session_active_ = false;
    LinkKind session_link_ = LinkKind::None;
    std::string session_phone_;
    int session_fps_ = 0;
    std::string session_codec_;
    bool in_call_ = false;
    MirrorState mirror_state_ = MirrorState::Off;
    std::atomic<MirrorZoom> mirror_zoom_{MirrorZoom::Video};
    std::atomic<bool> mirror_landscape_{false};
    bool applying_ = false;
    bool applying_gap_seen_ = false;
    uint64_t applying_since_ = 0;
    LinkKind applying_link_ = LinkKind::None; // what is being reconnected
    std::string notice_;
    uint64_t notice_until_ = 0;
    std::string expanded_;
    Hit confirm_ = Hit::None;
    uint64_t confirm_until_ = 0;
    bool guide_open_ = false; // wireless was just switched on and there is no phone for it yet
    bool advanced_open_ = false;
    bool status_open_ = false;
    // Drawer and gesture
    bool panel_open_ = false;
    bool page_visible_ = true;
    float scroll_ = 0;
    enum class ScrollTo { None, Phone, Advanced, End } scroll_to_ = ScrollTo::None;
    bool touching_ = false;
    bool dragging_ = false;
    float down_x_ = 0, down_y_ = 0, last_x_ = 0, last_y_ = 0, scroll_at_down_ = 0;
    Hit pressed_ = Hit::None;
    int pressed_index_ = 0;
    // Geometry of what is on screen
    int win_w_ = 0, win_h_ = 0;
    RectF panel_rect_, body_rect_;
    float content_h_ = 0;
    std::vector<HitBox> page_hits_;
    std::vector<HitBox> panel_hits_;

    // Render thread only
    Canvas page_canvas_, panel_canvas_, alert_canvas_, quick_canvas_;
    std::string drawn_alert_;
    int drawn_alert_w_ = 0, drawn_alert_h_ = 0; // of the window
    PageView drawn_page_;
    PanelView drawn_panel_;
    std::vector<Dot> dot_anchors_;
    bool page_drawn_ = false, panel_drawn_ = false;
    bool quick_drawn_ = false;
    int quick_drawn_language_ = -1;
    int quick_canvas_w_ = 0, quick_canvas_h_ = 0;
    int quick_mode_ = 0; // 0 = none, 1 = fullscreen->card, 2 = card->mirror, 3 = mirror->exit
    int quick_drawn_mode_ = 0;
    int quick_drawn_zoom_ = -1; // -1 = without the zoom button
    RectF quick_rect_; // window pixels; w = 0: not shown
    uint64_t quick_until_ = 0; // shortcut is visible until this time; hidden area still reveals it
    bool quick_full_video_ = false;
    bool quick_visible_ = false;
    float panel_pos_ = 0; // 0 closed .. 1 open
    uint64_t last_prepare_ = 0;
    int seen_w_ = 0, seen_h_ = 0;
    uint64_t size_since_ = 0;
};

} // namespace carplay
