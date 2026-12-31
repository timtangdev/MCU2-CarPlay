// Settings store, paired phones, touch routing, waiting page and settings drawer.
// With an argument, also writes the rendered pages there as PPM images: test_ui <dir>
#include "net/lwip_stack.h"
#include "airplay/airplay_session.h"
#include "app/reverse_restore.h"
#include "apple/lockdown.h"
#include "common/display_layout.h"
#include "common/log.h"
#include "config/phone_book.h"
#include "config/settings.h"
#include "input/touch_router.h"
#include "ui/app_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        std::exit(1); \
    } \
} while (0)

using namespace carplay;
using Hit = AppUi::Hit;
using Contacts = std::vector<HidTouchContact>;

namespace {

std::string g_shots;

std::string make_temp_dir() {
    char tmpl[] = "/tmp/carplay_test_ui_XXXXXX";
    CHECK(::mkdtemp(tmpl) != nullptr);
    return tmpl;
}

void write_text(const std::string& path, const std::string& text) {
    std::ofstream(path) << text;
}

void test_settings_store() {
    const std::string dir = make_temp_dir(), path = dir + "/settings.properties";
    CHECK(load_settings(path) == Settings{});
    CHECK(Settings{}.connection == ConnectionMode::WiredOnly); // wireless only when asked for
    Settings s;
    s.connection = ConnectionMode::PreferWired;
    s.size_level = 4;
    s.fps = 30;
    s.hevc = true;
    s.bg_render = true;
    s.media_panel = false;
    s.english = true;
    CHECK(save_settings(path, s));
    CHECK(load_settings(path) == s);
    CHECK(!s.needs_reconnect(s));
    CHECK(s.reverse_restore); // on unless switched off
    s.reverse_restore = false;
    CHECK(save_settings(path, s) && load_settings(path) == s);
    s.reverse_restore = true;
    Settings adv_only = s;
    adv_only.bg_render = false;
    adv_only.media_panel = true;
    adv_only.connection = ConnectionMode::WiredOnly;
    CHECK(!adv_only.needs_reconnect(s));
    Settings video_chg = s;
    video_chg.fps = 60;
    CHECK(video_chg.needs_reconnect(s));
    write_text(path, "connection=5g\ndisplay_level=9\nfps=abc\ncodec=vp9\nbg_render=maybe\nmedia_panel=huh\n=\ngarbage\nfuture=1\n");
    CHECK(load_settings(path) == Settings{});
    write_text(path, "fps=30\n");
    CHECK(load_settings(path).fps == 30 && load_settings(path).size_level == kDefaultDisplaySize);
    write_text(path, "language=en\n");
    CHECK(load_settings(path).english);
    write_text(path, "language=zh\n");
    CHECK(!load_settings(path).english);
    // Level numbers from before the sizes were redefined are not carried over; the rest is.
    write_text(path, "connection=auto\ndisplay_size=2\nfps=30\ncodec=h265\nbg_render=on\nmedia_panel=off\nlanguage=fr\n");
    s.size_level = kDefaultDisplaySize;
    s.english = false;
    CHECK(load_settings(path) == s);
    CHECK(!save_settings(dir + "/missing/settings.properties", s));
    CHECK(std::system(("rm -rf " + dir).c_str()) == 0);
    std::printf("[PASS] test_settings_store\n");
}

void test_phone_book() {
    const std::string dir = make_temp_dir();
    ::mkdir((dir + "/pairings").c_str(), 0700);
    write_text(dir + "/pairings/" + lockdown_pairing_file("0000-AAA"), "x");
    write_text(dir + "/pairings/" + lockdown_pairing_file("0000-BBB"), "x");
    write_text(dir + "/pairings/notes.txt", "x");
    CHECK(lockdown_phone_id("a/../b") == "a____b");
    {
        PhoneBook book(dir);
        CHECK(book.list().size() == 2);
        book.remember("0000-BBB", "小明的\n iPhone=1");
        book.remember("", "nobody");
    }
    PhoneBook book(dir);
    auto phones = book.list();
    CHECK(phones.size() == 2);
    CHECK(phones[0].wired_id == "0000-BBB" && phones[0].name == "小明的 iPhone=1");
    CHECK(phones[1].wired_id == "0000-AAA" && phones[1].name.empty());
    CHECK(book.forget("0000-BBB"));
    CHECK(book.list().size() == 1);
    CHECK(::access((dir + "/pairings/lockdown-0000-BBB.properties").c_str(), F_OK) != 0);
    CHECK(PhoneBook(dir).list()[0].wired_id == "0000-AAA");
    CHECK(std::system(("rm -rf " + dir).c_str()) == 0);
    std::printf("[PASS] test_phone_book\n");
}

// One phone, two pairings: joined once it has been seen over both links, whatever it is called.
void test_phone_book_joins_links() {
    const std::string dir = make_temp_dir();
    ::mkdir((dir + "/pairings").c_str(), 0700);
    const auto pair_cable = [&](const char* id) { write_text(dir + "/pairings/" + lockdown_pairing_file(id), "x"); };
    pair_cable("AAA");
    pair_cable("BBB");
    const std::string air1 = "bt:11:11:11:11:11:11", air2 = "bt:22:22:22:22:22:22";
    const std::vector<PairedPhone> air = {{"iPhone", "", air1}, {"iPhone", "", air2}};
    {
        PhoneBook book(dir);
        book.remember("AAA", "iPhone");
        book.remember("BBB", "iPhone");
        CHECK(book.list(air).size() == 4); // the same name proves nothing
        // The cable session tells the Bluetooth address that was paired for wireless.
        book.remember("AAA", "iPhone", "ctrl-1", "11:11:11:11:11:11");
        auto l = book.list(air);
        CHECK(l.size() == 3 && l[1].wired_id == "AAA" && l[1].wireless_id == air1);
        // Without it: the phone's pairing identity, if the name agrees too.
        book.remember(air2, "iPhone", "ctrl-2");
        CHECK(book.list(air).size() == 3);
        book.remember("BBB", "iPhone", "ctrl-2");
        l = book.list(air);
        CHECK(l.size() == 2 && l[1].wired_id == "BBB" && l[1].wireless_id == air2);
        // Renamed while on one link: still one phone, with the new name.
        book.remember("BBB", "小明的\n iPhone", "ctrl-2");
    }
    PhoneBook book(dir); // all of it survives a restart
    auto l = book.list(air);
    CHECK(l.size() == 2 && l[1].name == "小明的 iPhone" && l[1].wired_id == "BBB" && l[1].wireless_id == air2);
    // A second phone of the same person, with that person's identity but its own name, stays apart.
    pair_cable("CCC");
    book.remember("CCC", "小明的 iPhone 旧", "ctrl-2");
    CHECK(book.list(air).size() == 3);
    // One pairing goes, the other stays; the phone is found again when it is paired anew.
    CHECK(book.forget("BBB") && book.list(air).size() == 3);
    l = book.list(air);
    CHECK(std::count_if(l.begin(), l.end(), [&](const PairedPhone& p) { return p.wireless_id == air2 && p.wired_id.empty(); }) == 1);
    CHECK(::access((dir + "/pairings/" + lockdown_pairing_file("BBB")).c_str(), F_OK) != 0);
    CHECK(book.forget(air1));
    l = book.list({air[1]});
    CHECK(std::count_if(l.begin(), l.end(), [&](const PairedPhone& p) { return p.wired_id == "AAA" && p.wireless_id.empty(); }) == 1);
    CHECK(std::system(("rm -rf " + dir).c_str()) == 0);
    std::printf("[PASS] test_phone_book_joins_links\n");
}

void test_display_layout_and_info() {
    CHECK(view_area_for_window(1180, 1040) == kViewAreaCard);
    CHECK(view_area_for_window(1920, 1040) == kViewAreaMaximized);
    CHECK(view_area_for_window(1180, 980) == kViewAreaCardTopbar);
    const int widths[] = {280, 330, 420, 570, 750}, heights[] = {175, 206, 263, 356, 469};
    for (int l = 1; l <= kDisplaySizeLevels; ++l) {
        CHECK(display_size_mm(l).w == widths[l - 1] && display_size_mm(l).h == heights[l - 1]);
    }
    CHECK(display_size_mm(0).w == 420 && display_size_mm(99).w == 420);

    LwipStack stack;
    MfiAuth mfi;
    AirPlayPairingStore store;
    AirPlayServerConfig cfg;
    cfg.hevc = false;
    AirPlayServer plain(stack, mfi, store, cfg, {});
    PlistValue info = plain.build_info_plist();
    const PlistValue* disp = &info.get("displays")->array_val[0];
    CHECK(disp->get("widthPixels")->as_int() == 1920 && disp->get("heightPixels")->as_int() == 1200);
    CHECK(disp->get("widthPhysical")->as_int() == 420 && disp->get("heightPhysical")->as_int() == 263);
    CHECK(disp->get("maxFPS")->as_int() == 60);
    CHECK(disp->get("viewAreas")->array_val.size() == 3);
    CHECK(disp->get("viewAreas")->array_val[2].get("heightPixels")->as_int() == 980);
    CHECK(!info.get("hevcInfo") && !info.get("oemIcons"));

    // Without a microphone calls are not offered in any way; music and the rest stay.
    const auto entries = [](const PlistValue& in, const char* list, const char* audio_type) {
        int n = 0;
        for (const auto& e : in.get(list)->array_val) n += e.get("audioType") && e.get("audioType")->as_string() == audio_type;
        return n;
    };
    const auto inputs = [](const PlistValue& in) {
        int n = 0;
        for (const auto& e : in.get("audioFormats")->array_val) n += e.get("audioInputFormats") != nullptr;
        return n;
    };
    CHECK(entries(info, "audioFormats", "telephony") == 1 && entries(info, "audioLatencies", "telephony") == 1);
    CHECK(inputs(info) > 0 && info.get("hidDevices")->array_val.size() == 4);
    AirPlayServerConfig no_calls = cfg;
    no_calls.microphone = false;
    AirPlayServer quiet(stack, mfi, store, no_calls, {});
    info = quiet.build_info_plist();
    CHECK(entries(info, "audioFormats", "telephony") == 0 && entries(info, "audioLatencies", "telephony") == 0);
    CHECK(inputs(info) == 0 && info.get("hidDevices")->array_val.size() == 3);
    CHECK(entries(info, "audioFormats", "media") == 2 && entries(info, "audioFormats", "default") == 2);

    cfg.oem_icon_label = "投屏设置";
    cfg.oem_icon_png = {1, 2, 3};
    AirPlayServer srv(stack, mfi, store, cfg, {});
    srv.configure_display(display_size_mm(5), 30, true);
    info = srv.build_info_plist();
    disp = &info.get("displays")->array_val[0];
    CHECK(disp->get("widthPhysical")->as_int() == 750 && disp->get("maxFPS")->as_int() == 30);
    CHECK(info.get("hevcInfo"));
    CHECK(info.get("oemIconVisible")->as_bool() && info.get("oemIconLabel")->as_string() == "投屏设置");
    const PlistValue& icon = info.get("oemIcons")->array_val[0];
    CHECK(icon.get("widthPixels")->as_int() == 180 && icon.get("imageData")->data_val.size() == 3);
    std::printf("[PASS] test_display_layout_and_info\n");
}

// Copies one face of a .ttc collection into a stand-alone font file.
void extract_face(const std::string& ttc, int index, const std::string& out_path) {
    std::ifstream in(ttc, std::ios::binary);
    const std::string d((std::istreambuf_iterator<char>(in)), {});
    CHECK(d.size() > 12 && d.compare(0, 4, "ttcf") == 0);
    const auto u32 = [](const std::string& s, size_t at) {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v = (v << 8) | static_cast<uint8_t>(s[at + i]);
        return v;
    };
    const size_t face = u32(d, 12 + 4 * index);
    const size_t tables = u32(d, face + 4) >> 16;
    std::string head = d.substr(face, 12 + 16 * tables), body;
    for (size_t t = 0; t < tables; ++t) {
        const size_t rec = 12 + 16 * t, off = u32(head, rec + 8), len = u32(head, rec + 12);
        const size_t at = head.size() + body.size();
        body += d.substr(off, len);
        body.resize((body.size() + 3) & ~size_t{3});
        for (int i = 0; i < 4; ++i) head[rec + 8 + i] = static_cast<char>(at >> (24 - 8 * i));
    }
    std::ofstream(out_path, std::ios::binary) << head << body;
}

// The car has one .otf per region; the Japanese one sorts first and contains the same characters.
void test_font_prefers_simplified() {
    const std::string ttc = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc";
    const std::string dir = make_temp_dir();
    extract_face(ttc, 0, dir + "/NotoSansCJKjp-Regular.otf");
    {
        Font only_japanese;
        CHECK(only_japanese.load("", {dir}) && only_japanese.family() == "Noto Sans CJK JP");
    }
    extract_face(ttc, 2, dir + "/NotoSansCJKsc-Regular.otf");
    Font f;
    CHECK(f.load(dir + "/missing.otf", {dir}) && f.family() == "Noto Sans CJK SC");
    Font none;
    CHECK(!none.load("", {dir + "/empty"}) && none.family().empty());
    CHECK(std::system(("rm -rf " + dir).c_str()) == 0);
    std::printf("[PASS] test_font_prefers_simplified\n");
}

HidTouchContact at(int x, int y, bool down) {
    HidTouchContact c;
    c.x = static_cast<uint16_t>(x);
    c.y = static_cast<uint16_t>(y);
    c.down = down;
    return c;
}

void test_touch_router() {
    bool ui_active = false;
    std::vector<Contacts> phone, ui;
    TouchRouter r([&]() { return ui_active; }, [&](const Contacts& c) { phone.push_back(c); },
                  [&](const Contacts& c) { ui.push_back(c); });
    // Plain phone gesture passes through untouched.
    r.route({at(1, 1, true)});
    r.route({at(5, 5, true), at(9, 9, true)});
    r.route({at(5, 5, false), at(9, 9, true)});
    r.route({at(9, 9, false)});
    CHECK(phone.size() == 4 && phone[1].size() == 2 && ui.empty());
    // Drawer opens under a resting finger: the phone sees a release, nobody gets the rest.
    phone.clear();
    r.route({at(10, 20, true)});
    ui_active = true;
    r.ui_opened();
    CHECK(phone.size() == 2 && !phone[1][0].down && phone[1][0].x == 10 && phone[1][0].y == 20);
    r.route({at(11, 21, true)});
    r.route({at(11, 21, false)});
    CHECK(phone.size() == 2 && ui.empty());
    // UI gesture; the UI closes before the finger lifts.
    r.route({at(1, 2, true)});
    CHECK(ui.size() == 1);
    ui_active = false;
    r.route({at(1, 3, true)});
    r.route({at(1, 3, false)});
    CHECK(ui.size() == 2 && ui[1].empty() && phone.size() == 2);
    // Next gesture is the phone's again; hiding the window cancels it as before.
    r.route({at(4, 4, true)});
    r.route({});
    CHECK(phone.size() == 4 && phone[3].empty());
    // A message on top of the picture: only gestures that begin on it, and those as a whole.
    phone.clear();
    ui.clear();
    TouchRouter n([] { return false; }, [&](const Contacts& c) { phone.push_back(c); },
                  [&](const Contacts& c) { ui.push_back(c); }, [](const HidTouchContact& c) { return c.y < 100; });
    n.route({at(5, 50, true)});
    n.route({at(5, 150, true)});
    n.route({at(5, 150, false)});
    CHECK(phone.empty() && ui.size() == 3);
    n.route({at(5, 150, true)});
    n.route({at(5, 50, true)});
    n.route({at(5, 50, false)});
    CHECK(phone.size() == 3 && ui.size() == 3);
    std::printf("[PASS] test_touch_router\n");
}

void save_shot(const std::string& name, const AppUi::Frame& f, int w, int h) {
    if (g_shots.empty()) return;
    std::vector<float> px(static_cast<size_t>(w) * h * 3);
    const auto over = [&](int x, int y, float r, float g, float b, float a) { // premultiplied 0..255
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        float* p = &px[(static_cast<size_t>(y) * w + x) * 3];
        p[0] = r + p[0] * (1 - a); p[1] = g + p[1] * (1 - a); p[2] = b + p[2] * (1 - a);
    };
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        // Without the page, a bright stand-in for the CarPlay picture.
        if (f.page) {
            const uint8_t* s = f.page->data() + (static_cast<size_t>(y) * w + x) * 4;
            over(x, y, s[0], s[1], s[2], 1);
        } else {
            const bool tile = (x % 200) > 40 && (y % 220) > 60 && x > 120;
            over(x, y, tile ? 90 + x * 120 / w : 28, tile ? 140 : 44, tile ? 220 - y * 100 / h : 84, 1);
        }
    }
    for (const auto& d : f.dots) {
        for (int y = int(d.y - d.radius) - 1; y <= d.y + d.radius + 1; ++y)
            for (int x = int(d.x - d.radius) - 1; x <= d.x + d.radius + 1; ++x) {
                const float dx = x + 0.5f - d.x, dy = y + 0.5f - d.y;
                if (dx * dx + dy * dy > d.radius * d.radius) continue;
                if (d.ring > 0 && dx * dx + dy * dy < (d.radius - d.ring) * (d.radius - d.ring)) continue;
                const float a = d.color.a;
                over(x, y, d.color.r * a * 255, d.color.g * a * 255, d.color.b * a * 255, a);
            }
    }
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) over(x, y, 0, 0, 0, f.dim);
    if (f.panel) {
        for (int y = 0; y < f.panel->height(); ++y) for (int x = 0; x < f.panel->width(); ++x) {
            const uint8_t* s = f.panel->data() + (static_cast<size_t>(y) * f.panel->width() + x) * 4;
            over(x + int(f.panel_rect.x), y + int(f.panel_rect.y), s[0], s[1], s[2], s[3] / 255.0f);
        }
    }
    if (f.alert) {
        for (int y = 0; y < f.alert->height(); ++y) for (int x = 0; x < f.alert->width(); ++x) {
            const uint8_t* s = f.alert->data() + (static_cast<size_t>(y) * f.alert->width() + x) * 4;
            over(x + int(f.alert_rect.x), y + int(f.alert_rect.y), s[0], s[1], s[2], s[3] / 255.0f);
        }
    }
    std::ofstream out(g_shots + "/" + name + ".ppm", std::ios::binary);
    out << "P6\n" << w << " " << h << "\n255\n";
    for (float v : px) out.put(static_cast<char>(static_cast<uint8_t>(std::min(255.0f, v))));
}

struct Harness {
    int w, h;
    bool video = false;
    uint64_t t = now_ms();
    ApplyResult result = ApplyResult::Restarting;
    std::vector<Settings> applied;
    std::vector<std::string> forgotten; // "wired id|wireless id"
    std::vector<bool> pairing;
    int connects = 0;
    std::function<void()> wifi_on;
    std::function<void()> during_apply;
    AppUi ui;

    Harness(int w_, int h_)
        : w(w_), h(h_),
          ui("", {[this](const Settings& s) {
                       applied.push_back(s);
                       if (during_apply) during_apply();
                       return result;
                   },
                  [this](const std::string& wired, const std::string& air) { forgotten.push_back(wired + "|" + air); },
                  [this](bool on) { pairing.push_back(on); },
                  [this] { ++connects; },
                  [this] { if (wifi_on) wifi_on(); },
                  nullptr}) {}

    AppUi::Frame settle() { // long enough for the slide and the resize delay
        for (int i = 0; i < 20; ++i) { t += 30; ui.prepare(w, h, video, t); }
        t += 30;
        return ui.prepare(w, h, video, t);
    }
    HidTouchContact contact(float x, float y, bool down) const {
        const PixelSize va = view_area_size(view_area_for_window(w, h));
        return at(static_cast<int>(x * va.w / w), static_cast<int>(y * va.h / h), down);
    }
    void tap(float x, float y) {
        ui.on_touch({contact(x, y, true)});
        ui.on_touch({contact(x, y, false)});
        settle();
    }
    RectF find(Hit id, int index) {
        for (const auto& b : ui.hit_boxes_for_test()) if (b.id == id && b.index == index) return b.rect;
        return {};
    }
    void tap(Hit id, int index = 0) {
        const RectF r = find(id, index);
        CHECK(r.w > 0);
        tap(r.cx(), r.cy());
    }
    void drag(float x, float y0, float y1) {
        ui.on_touch({contact(x, y0, true)});
        ui.on_touch({contact(x, (y0 + y1) / 2, true)});
        ui.on_touch({contact(x, y1, true)});
        ui.on_touch({contact(x, y1, false)});
        settle();
    }
};

const std::vector<PairedPhone> kPhones = {
    {"小明的 iPhone", "A", ""}, {"Dad’s iPhone 15 Pro Max with a very long name", "B", "bt:B"}};

void test_drawer() {
    const int sizes[][2] = {{1180, 1040}, {1920, 1040}, {1180, 980}};
    for (const auto& sz : sizes) {
        Harness x(sz[0], sz[1]);
        x.ui.set_phones(kPhones, "");
        x.settle();
        CHECK(x.ui.wants_touch());
        const std::string tag = std::to_string(x.w) + "x" + std::to_string(x.h);

        // Press feedback must not repaint the page.
        const RectF b = x.find(Hit::OpenSettings, 0);
        const size_t dots = x.settle().dots.size();
        x.ui.on_touch({x.contact(b.cx(), b.cy(), true)});
        AppUi::Frame f = x.ui.prepare(x.w, x.h, false, x.t += 16);
        CHECK(!f.page_changed && f.dots.size() == dots + 1 && f.dots.back().stretch > 0);
        x.ui.on_touch({x.contact(b.cx(), b.cy(), false)});
        f = x.ui.prepare(x.w, x.h, false, x.t += 16);
        CHECK(!f.page_changed && f.dots.size() == dots && f.panel);
        f = x.settle();
        CHECK(f.panel && f.panel_rect.x > x.w * 0.5f && f.panel_rect.right() <= x.w && f.dim > 0.4f);
        CHECK(!f.panel_changed && !f.page_changed); // nothing is redrawn while idle
        save_shot("drawer-idle-" + tag, f, x.w, x.h);
        // Every control stays inside the drawer; those outside the scroll area are fully visible.
        for (const auto& b : x.ui.hit_boxes_for_test()) {
            CHECK(b.rect.x >= f.panel_rect.x && b.rect.right() <= f.panel_rect.right());
            if (!b.scrolls) CHECK(b.rect.y >= f.panel_rect.y && b.rect.bottom() <= f.panel_rect.bottom());
            CHECK(b.rect.h >= 48 && b.rect.w >= 60);
        }

        // Nothing changed: the button does nothing.
        x.tap(Hit::Apply);
        CHECK(x.applied.empty());
        x.tap(Hit::Size, 3);
        x.tap(Hit::Fps, 30);
        x.tap(Hit::Codec, 1);
        // Closing without saving throws the edits away.
        x.tap(Hit::Done);
        CHECK(!x.settle().panel);
        x.tap(Hit::OpenSettings);
        x.tap(Hit::Apply);
        CHECK(x.applied.empty());

        // No phone: only saves and stays open.
        x.result = ApplyResult::Saved;
        x.tap(Hit::Size, 5);
        x.tap(Hit::Apply);
        CHECK(x.applied.size() == 1 && x.applied[0].size_level == 5 && x.applied[0].fps == 60);
        CHECK(x.settle().panel);

        // Failed save keeps the edit so it can be retried.
        x.result = ApplyResult::Failed;
        x.tap(Hit::Size, 2);
        x.tap(Hit::Apply);
        x.tap(Hit::Apply);
        CHECK(x.applied.size() == 3 && x.settle().panel);

        // Tap on the free area to the left closes.
        x.tap(100, 500);
        CHECK(!x.settle().panel);
    }
    std::printf("[PASS] test_drawer (3 window sizes)\n");
}

void test_drawer_over_video() {
    Harness x(1180, 1040);
    x.video = true;
    x.ui.set_phones(kPhones, "A");
    x.ui.set_phase(LinkPhase::Connecting);
    x.ui.set_session(true, "小明的 iPhone", 60);
    x.ui.set_video_info("H.264");
    AppUi::Frame f = x.settle();
    CHECK(!f.page && !f.panel && f.dots.empty() && !x.ui.wants_touch());

    x.ui.open_panel();
    CHECK(x.ui.wants_touch());
    f = x.settle();
    CHECK(!f.page && f.panel);
    // The phone in use cannot be forgotten; others need a second tap.
    const float top = x.find(Hit::Size, 1).y;
    x.drag(x.find(Hit::Size, 4).cx(), 760, 150); // the list starts below the fold
    const auto forget_buttons = [&] {
        int n = 0;
        for (const auto& b : x.ui.hit_boxes_for_test()) n += b.id == Hit::ForgetWired || b.id == Hit::ForgetWireless || b.id == Hit::ForgetAll;
        return n;
    };
    CHECK(forget_buttons() == 0); // nothing to hit by accident while the phones are closed
    x.tap(Hit::TogglePhone, 0);
    CHECK(forget_buttons() == 0);
    save_shot("drawer-phone-in-use", x.settle(), x.w, x.h);
    x.tap(Hit::TogglePhone, 1); // opens this one and closes the other, scrolled into view
    CHECK(forget_buttons() == 3);
    for (Hit h : {Hit::ForgetWired, Hit::ForgetWireless, Hit::ForgetAll}) {
        CHECK(x.find(h, 1).w >= 60 && x.find(h, 1).h >= 48);
    }
    save_shot("drawer-phone-open", x.settle(), x.w, x.h);
    x.tap(Hit::ForgetWired, 1);
    CHECK(x.forgotten.empty());
    x.tap(Hit::ForgetAll, 1); // another button asks its own question
    CHECK(x.forgotten.empty());
    x.tap(Hit::TogglePhone, 1); // any other tap cancels
    x.tap(Hit::TogglePhone, 1);
    x.tap(Hit::ForgetAll, 1);
    CHECK(x.forgotten.empty());
    x.tap(Hit::ForgetAll, 1);
    x.tap(Hit::ForgetWireless, 1);
    x.tap(Hit::ForgetWireless, 1);
    x.tap(Hit::ForgetWired, 1);
    x.tap(Hit::ForgetWired, 1);
    CHECK((x.forgotten == std::vector<std::string>{"B|bt:B", "|bt:B", "B|"}));
    x.tap(Hit::TogglePhone, 1);
    x.drag(x.find(Hit::Fps, 60).cx(), 300, 1000);
    x.drag(x.find(Hit::Fps, 60).cx(), 300, 1000);
    x.tap(Hit::Size, 2);
    x.drag(x.find(Hit::Size, 4).cx(), 700, 450);
    x.drag(x.find(Hit::Size, 4).cx(), 450, 900);
    CHECK(x.find(Hit::Size, 1).y == top);

    // Scrolling: a drag moves the list and is not a tap.
    const float before = x.find(Hit::Size, 1).y;
    x.drag(x.find(Hit::Size, 4).cx(), 820, 40);
    const float scrolled = x.find(Hit::Size, 1).y;
    CHECK(scrolled < before - 50);
    x.tap(Hit::ToggleStatus); // opens and scrolls the details into view
    CHECK(x.find(Hit::Size, 1).y < scrolled - 100);
    save_shot("drawer-status", x.settle(), x.w, x.h);
    x.drag(x.find(Hit::Size, 4).cx(), 200, 900);
    x.drag(x.find(Hit::Size, 4).cx(), 200, 900);
    CHECK(x.find(Hit::Size, 1).y == before);

    // Not during a call.
    x.ui.set_in_call(true);
    x.settle();
    save_shot("drawer-in-call", x.settle(), x.w, x.h);
    x.tap(Hit::Apply);
    CHECK(x.applied.empty());
    x.ui.set_in_call(false);
    x.settle();
    save_shot("drawer-video", x.settle(), x.w, x.h);
    // A second finger turns the tap into nothing.
    const RectF b = x.find(Hit::Apply, 0);
    x.ui.on_touch({x.contact(b.cx(), b.cy(), true)});
    x.ui.on_touch({x.contact(b.cx(), b.cy(), true), x.contact(10, 10, true)});
    x.ui.on_touch({x.contact(b.cx(), b.cy(), false)});
    x.settle();
    CHECK(x.applied.empty());
    x.tap(Hit::Apply);
    CHECK(x.applied.size() == 1 && x.applied[0].size_level == 2);
    CHECK(!x.settle().panel && !x.ui.wants_touch());

    // The picture goes away, comes back.
    x.ui.set_session(false, "", 60);
    x.ui.set_phase(LinkPhase::WaitingUsb);
    x.video = false;
    x.t = now_ms(); // the simulated clock has run ahead of the one set_phase uses
    f = x.settle();
    CHECK(f.page && x.ui.wants_touch() && f.page_kind == AppUi::Page::Applying);
    save_shot("page-applying", f, x.w, x.h);
    x.ui.set_phase(LinkPhase::Connecting);
    CHECK(x.settle().page_kind == AppUi::Page::Applying);
    x.video = true;
    CHECK(!x.settle().page);
    // Done applying: the next interruption is an ordinary one.
    x.video = false;
    CHECK(x.settle().page_kind == AppUi::Page::Connecting);

    // Cable pulled while applying: ask for the phone again instead of waiting forever.
    x.ui.open_panel();
    x.settle();
    x.tap(Hit::Size, 4);
    // The USB thread may tear the session down before the apply call even returns.
    AppUi::Page seen = AppUi::Page::WaitingUsb;
    x.during_apply = [&]() {
        x.ui.set_phase(LinkPhase::WaitingUsb);
        x.t = now_ms() + 1000; // real clock, but past the redraw delay after a resize
        seen = x.ui.prepare(x.w, x.h, false, x.t).page_kind;
    };
    x.tap(Hit::Apply);
    CHECK(seen == AppUi::Page::Applying);
    x.during_apply = nullptr;
    CHECK(x.applied.size() == 2);
    x.ui.set_phase(LinkPhase::WaitingUsb);
    x.t = now_ms();
    CHECK(x.settle().page_kind == AppUi::Page::Applying);
    x.t += 11000;
    CHECK(x.settle().page_kind == AppUi::Page::WaitingUsb);

    // Advanced settings: collapsible, hot-applied without reconnecting (even during a call).
    x.video = true;
    x.ui.set_session(true, "小明的 iPhone", 60);
    x.ui.set_in_call(true);
    x.ui.open_panel();
    f = x.settle();
    CHECK(x.find(Hit::BgRender, 1).w == 0 && x.find(Hit::MediaPanel, 0).w == 0);
    x.drag(x.find(Hit::Size, 4).cx(), 800, 100); // scroll down to bring Advanced card into view
    x.tap(Hit::ToggleAdvanced);
    f = x.settle();
    CHECK(x.find(Hit::BgRender, 1).w >= 60 && x.find(Hit::BgRender, 1).h >= 48);
    CHECK(x.find(Hit::MediaPanel, 0).w >= 60 && x.find(Hit::MediaPanel, 0).h >= 48);
    save_shot("drawer-advanced", f, x.w, x.h);
    x.result = ApplyResult::Applied;
    x.tap(Hit::ReverseRestore, 0);
    x.tap(Hit::BgRender, 1);
    x.tap(Hit::MediaPanel, 0);
    x.tap(Hit::Apply);
    CHECK(x.applied.size() == 3 && x.applied[2].bg_render && !x.applied[2].media_panel && !x.applied[2].reverse_restore);
    CHECK(x.settle().panel); // stays open, no reconnect / Page::Applying!
    x.ui.set_in_call(false);
    std::printf("[PASS] test_drawer_over_video\n");
}

void test_reverse_restore() {
    using R = ReverseRestore;
    using A = R::Action;
    CHECK(parse_gear("R") == Gear::Reverse && parse_gear("DI_GEAR_D") == Gear::Drive && parse_gear("Park") == Gear::Park);
    CHECK(parse_gear("4") == Gear::Drive && parse_gear("<invalid>") == Gear::Unknown && parse_gear("") == Gear::Unknown);
    const auto car = [](Gear g, bool camera, const char* app = "", bool brake = false) { return CarView{g, camera, brake, app}; };
    { // reverse, drive, and only when the camera is gone
        R r;
        CHECK(!r.watching());
        r.hidden(1000);
        CHECK(r.watching() && r.update(car(Gear::Drive, false), 1200) == A::None); // the gear can come late
        CHECK(r.update(car(Gear::Reverse, true), 1700) == A::None);
        CHECK(r.update(car(Gear::Drive, true), 9000) == A::None);
        CHECK(r.update(car(Gear::Drive, false), 9500) == A::None);
        CHECK(r.update(car(Gear::Reverse, true), 10000) == A::None); // turning round
        CHECK(r.update(car(Gear::Drive, false, "Cameras"), 12000) == A::None);
        CHECK(r.update(car(Gear::Drive, false), 12500) == A::None);
        CHECK(r.update(car(Gear::Drive, false), 13000) == A::Reopen);
        CHECK(r.update(car(Gear::Drive, false), 14000) == A::None);
        r.shown();
        CHECK(!r.watching());
    }
    { // put away by the user
        R r;
        r.hidden(0);
        r.update(car(Gear::Drive, false), 3000);
        r.update(car(Gear::Drive, false), 4000);
        CHECK(!r.watching());
    }
    // Parked, or another app opened meanwhile: stays closed. The gear may be unreadable.
    for (const CarView& end : {car(Gear::Park, false), car(Gear::Unknown, false, "", true), car(Gear::Drive, false, "media")}) {
        R r;
        r.hidden(0);
        r.update(car(Gear::Unknown, true), 500);
        CHECK(r.update(end, 5000) == A::None && !r.watching());
    }
    { // QtCar may need to be asked twice, not more
        R r;
        r.hidden(0);
        r.update(car(Gear::Reverse, true), 500);
        CHECK(r.update(car(Gear::Drive, false), 5000) == A::Reopen);
        CHECK(r.update(car(Gear::Drive, false), 10000) == A::Reopen);
        CHECK(r.update(car(Gear::Drive, false), 15000) == A::None && !r.watching());
    }
    { // parked right after: not asked again
        R r;
        r.hidden(0);
        r.update(car(Gear::Reverse, true), 500);
        CHECK(r.update(car(Gear::Drive, false), 5000) == A::Reopen);
        CHECK(r.update(car(Gear::Park, false), 10000) == A::None && !r.watching());
    }
    { // only in Drive: waits in N, and as long as the gear cannot be read
        R r;
        r.hidden(0);
        r.update(car(Gear::Reverse, true), 500);
        CHECK(r.update(car(Gear::Neutral, false), 5000) == A::None && r.watching());
        CHECK(r.update(car(Gear::Unknown, false), 9000) == A::None && r.watching());
        CHECK(r.update(car(Gear::Drive, false), 9500) == A::Reopen);
    }
    std::printf("[PASS] test_reverse_restore\n");
}

void test_waiting_page() {
    const int sizes[][2] = {{1180, 1040}, {1920, 1040}, {1180, 980}, {600, 400}};
    const std::pair<LinkPhase, const char*> phases[] = {
        {LinkPhase::WaitingUsb, "usb"}, {LinkPhase::WaitingTrust, "trust"},
        {LinkPhase::Connecting, "connecting"}, {LinkPhase::Failed, "failed"}};
    for (const auto& sz : sizes) {
        Harness x(sz[0], sz[1]);
        // The first time every step is explained; whoever knows it gets one line.
        save_shot("page-first-time-" + std::to_string(x.w) + "x" + std::to_string(x.h), x.settle(), x.w, x.h);
        x.ui.set_phones(kPhones, "");
        CHECK(x.settle().page && x.settle().page_kind == AppUi::Page::WaitingUsb);
        for (const auto& p : phases) {
            x.ui.set_phase(p.first);
            AppUi::Frame f = x.settle();
            CHECK(f.page && f.page->width() == x.w && f.page->height() == x.h);
            const RectF b = x.find(Hit::OpenSettings, 0);
            CHECK(b.x > x.w * 0.6f && b.right() < x.w && b.y > 0 && b.h >= 48);
            save_shot(std::string("page-") + p.second + "-" + std::to_string(x.w) + "x" + std::to_string(x.h),
                      f, x.w, x.h);
        }
        x.ui.set_phase(LinkPhase::Connecting);
        x.t = now_ms();
        CHECK(x.settle().page_kind == AppUi::Page::Connecting);
        x.t += 46000;
        CHECK(x.settle().page_kind == AppUi::Page::Failed); // stuck
        // While the window is changing size the old picture is kept, then redrawn once.
        int redraws = 0;
        for (int i = 0; i < 20; ++i) {
            x.t += 16;
            x.w += i < 10 ? 7 : 0;
            redraws += x.ui.prepare(x.w, x.h, false, x.t).page_changed ? 1 : 0;
        }
        CHECK(redraws == 1);
    }
    std::printf("[PASS] test_waiting_page (4 states, 4 window sizes)\n");
}

// What only shows for a few seconds. The clock of a fresh harness is still close to the real one.
void test_short_lived_messages() {
    const Hit buttons[] = {Hit::ForgetWired, Hit::ForgetWireless, Hit::ForgetAll};
    for (Hit h : buttons) {
        Harness x(1180, 1040);
        x.ui.set_phones({{"小明的 iPhone", "A", "bt:A"}}, "");
        const auto frame = [&] { // redraw without running the clock ahead
            for (int i = 0; i < 3; ++i) x.ui.prepare(x.w, x.h, false, x.t += 60);
            return x.ui.prepare(x.w, x.h, false, x.t += 60);
        };
        frame();
        x.ui.open_panel();
        frame(); frame();
        const auto tap = [&](Hit id) {
            const RectF r = x.find(id, 0);
            CHECK(r.w > 0);
            x.ui.on_touch({x.contact(r.cx(), r.cy(), true)});
            x.ui.on_touch({x.contact(r.cx(), r.cy(), false)});
            return frame();
        };
        x.drag(x.find(Hit::Size, 4).cx(), 800, 100);
        tap(Hit::TogglePhone);
        frame();
        const RectF at = x.find(h, 0);
        AppUi::Frame f = tap(h);
        CHECK(f.panel_changed || x.find(h, 0).w > 0);
        // The question must not push the button away, nor below the edge: people tap twice in one place.
        const RectF now = x.find(h, 0);
        CHECK(now.x == at.x && now.y == at.y && now.bottom() < x.find(Hit::Apply, 0).y - 60);
        if (h == Hit::ForgetAll) save_shot("drawer-confirm-forget", f, x.w, x.h);
        if (h == Hit::ForgetWired) save_shot("drawer-confirm-wired", f, x.w, x.h);
        CHECK(x.forgotten.empty());
        x.ui.on_touch({x.contact(at.cx(), at.cy(), true)});
        x.ui.on_touch({x.contact(at.cx(), at.cy(), false)});
        CHECK(x.forgotten.size() == 1);
    }
    Harness x(1180, 1040);
    x.ui.set_wireless({WirelessPhase::NoPhone, "", ""});
    x.settle();
    x.t = now_ms();
    x.ui.show_notice("没有手机完成配对，可以再试一次");
    AppUi::Frame f = x.ui.prepare(x.w, x.h, false, x.t += 200);
    CHECK(f.page_changed); // told on the page when the drawer is closed
    save_shot("page-wireless-failed", f, x.w, x.h);
    x.t += 4000;
    CHECK(x.ui.prepare(x.w, x.h, false, x.t).page_changed);
    std::printf("[PASS] test_short_lived_messages\n");
}

// On top of CarPlay, for some seconds, without taking touches.
void test_alert() {
    Harness x(1180, 1040);
    x.video = true;
    x.ui.set_session(true, "小明的 iPhone", 60);
    x.t = now_ms();
    CHECK(!x.settle().alert && !x.ui.has_alert(x.t));
    x.ui.show_alert("没有收到麦克风声音，对方可能听不见你说话");
    x.t = now_ms();
    AppUi::Frame f = x.ui.prepare(x.w, x.h, true, x.t);
    CHECK(f.alert && f.alert_changed && !f.page && !x.ui.wants_touch());
    CHECK(x.ui.has_alert(x.t)); // the renderer draws for it, even if the phone sends no new picture
    CHECK(f.alert_rect.x > 0 && f.alert_rect.right() < x.w && f.alert_rect.y > 0 && f.alert_rect.bottom() < x.h / 3);
    f = x.ui.prepare(x.w, x.h, true, x.t += 100);
    CHECK(f.alert && !f.alert_changed);
    save_shot("alert-microphone", f, x.w, x.h);
    x.ui.show_alert("电话正在使用车机蓝牙，不是 CarPlay。请在手机通话界面点“音频”，选择 CarPlay");
    f = x.ui.prepare(x.w, x.h, true, x.t += 100);
    CHECK(f.alert && f.alert_changed && f.alert_rect.right() < x.w);
    save_shot("alert-factory-call", f, x.w, x.h);
    f = x.ui.prepare(x.w, x.h * 2 / 3, true, x.t += 100); // its size follows the window's height
    CHECK(f.alert && f.alert_changed);
    CHECK(!x.ui.prepare(x.w, x.h, true, x.t + 13000).alert && !x.ui.has_alert(x.t + 13000));
    std::printf("[PASS] test_alert\n");
}

// On top of CarPlay until it is closed or over.
void test_slow_wifi_note() {
    Harness x(1180, 1040);
    x.video = true;
    x.ui.set_session(true, "小明的 iPhone", 60);
    x.t = now_ms();
    x.settle();
    x.ui.set_slow_wifi(1);
    AppUi::Frame f = x.ui.prepare(x.w, x.h, true, x.t += 60000);
    CHECK(f.alert && x.ui.has_alert(x.t) && !x.ui.wants_touch());
    save_shot("note-slow-wifi", f, x.w, x.h);
    const RectF r = f.alert_rect;
    CHECK(x.ui.on_note(x.contact(r.cx(), r.cy(), true)) && !x.ui.on_note(x.contact(r.cx(), r.bottom() + 40, true)));
    // Sliding off it does not close it, a tap does.
    x.ui.on_touch({x.contact(r.cx(), r.cy(), true)});
    x.ui.on_touch({x.contact(r.cx(), r.bottom() + 200, true)});
    x.ui.on_touch({x.contact(r.cx(), r.bottom() + 200, false)});
    CHECK(x.ui.prepare(x.w, x.h, true, x.t += 100).alert);
    x.tap(r.cx(), r.cy());
    CHECK(!x.ui.prepare(x.w, x.h, true, x.t += 100).alert && !x.ui.has_alert(x.t));
    CHECK(!x.ui.on_note(x.contact(r.cx(), r.cy(), true)));
    // The session came back: closed is closed. The next time it is shown again, and goes away by itself.
    x.ui.set_slow_wifi(0);
    x.ui.set_slow_wifi(1);
    CHECK(!x.ui.prepare(x.w, x.h, true, x.t += 100).alert);
    x.ui.set_slow_wifi(2);
    CHECK(x.ui.prepare(x.w, x.h, true, x.t += 100).alert);
    x.ui.set_slow_wifi(0);
    CHECK(!x.ui.prepare(x.w, x.h, true, x.t += 100).alert);
    std::printf("[PASS] test_slow_wifi_note\n");
}

// The page about the car's Wi-Fi being off can switch it on.
void test_switch_wifi_on() {
    Harness x(1180, 1040);
    int asked = 0;
    x.wifi_on = [&] { ++asked; };
    WirelessStatus off;
    off.phase = WirelessPhase::Unavailable;
    off.issue = WirelessIssue::WifiOff;
    x.ui.set_wireless(off);
    x.t = now_ms();
    save_shot("page-wifi-off", x.settle(), x.w, x.h);
    CHECK(x.find(Hit::SwitchWifiOn, 0).w > 0);
    x.tap(Hit::SwitchWifiOn);
    x.tap(Hit::SwitchWifiOn); // once is enough
    CHECK(asked == 1);
    x.ui.wifi_stays_off();
    x.t = now_ms();
    save_shot("page-wifi-stays-off", x.settle(), x.w, x.h);
    x.tap(Hit::SwitchWifiOn);
    CHECK(asked == 2);
    off.issue = WirelessIssue::Hotspot;
    x.ui.set_wireless(off);
    x.settle();
    CHECK(x.find(Hit::SwitchWifiOn, 0).w == 0);
    for (const auto issue : {WirelessIssue::PhoneForgot, WirelessIssue::NotAllowed}) {
        off.issue = issue;
        off.phone = "小明的 iPhone";
        x.ui.set_wireless(off);
        x.settle();
        const int before = x.connects;
        const size_t pairs = x.pairing.size();
        CHECK(x.find(Hit::ConnectWireless, 0).right() < x.w && x.find(Hit::PairWireless, 1).x > 0);
        x.tap(Hit::ConnectWireless);
        x.ui.set_wireless(off);
        x.settle();
        x.tap(Hit::PairWireless, 1);
        CHECK(x.connects == before + 1 && x.pairing.size() == pairs + 1 && x.pairing.back());
    }
    std::printf("[PASS] test_switch_wifi_on\n");
}

void test_connection_mode() {
    const std::vector<PairedPhone> phones = {{"小明的 iPhone", "A", "bt:11:22:33:44:55:66"}};
    Harness x(1180, 1040);
    x.t = now_ms();
    x.ui.set_phones(phones, "");
    const auto show = [&](LinkPhase cable, const WirelessStatus& wireless) {
        x.ui.set_phase(cable);
        x.ui.set_wireless(wireless);
        x.t = std::max(x.t, now_ms());
        return x.settle();
    };
    using P = AppUi::Page;
    using W = WirelessPhase;
    const auto pairing = [](const char* code) { return WirelessStatus{W::Pairing, "Tesla Model 3", code}; };
    const auto air = [](W phase) { return WirelessStatus{phase, "", ""}; };
    using I = WirelessIssue;
    const auto trouble = [](I issue) { WirelessStatus s; s.phase = W::Unavailable; s.issue = issue; s.phone = "小红的 iPhone"; return s; };
    x.ui.set_blocked_phone("小明的 iPhone");
    // What the waiting page says for both links together.
    const std::tuple<LinkPhase, WirelessStatus, P, const char*> pages[] = {
        {LinkPhase::WaitingUsb, air(W::Off), P::WaitingUsb, nullptr},
        {LinkPhase::WaitingUsb, air(W::Waiting), P::WaitingAny, "wireless-waiting"},
        {LinkPhase::WaitingUsb, air(W::NoPhone), P::WirelessNoPhone, "wireless-no-phone"},
        {LinkPhase::WaitingUsb, air(W::Connecting), P::WirelessConnecting, "wireless-connecting"},
        {LinkPhase::WaitingUsb, air(W::Unavailable), P::WirelessUnavailable, "wireless-unavailable"},
        {LinkPhase::WaitingUsb, trouble(I::Bluetooth), P::WirelessUnavailable, "wireless-no-bluetooth"},
        {LinkPhase::WaitingUsb, trouble(I::BluetoothStarting), P::WaitingBluetooth, "wireless-waiting-bluetooth"},
        {LinkPhase::Connecting, trouble(I::BluetoothStarting), P::Connecting, nullptr},
        {LinkPhase::WaitingUsb, trouble(I::Hotspot), P::WirelessUnavailable, "wireless-no-hotspot"},
        {LinkPhase::WaitingUsb, trouble(I::PhoneForgot), P::WirelessUnavailable, "wireless-phone-forgot"},
        {LinkPhase::WaitingUsb, trouble(I::NotAllowed), P::WirelessUnavailable, "wireless-not-allowed"},
        {LinkPhase::WaitingUsb, trouble(I::WifiOff), P::WirelessUnavailable, "wireless-wifi-off"},
        {LinkPhase::WaitingUsb, trouble(I::FactoryPairing), P::FactoryPaired, "blocked-wireless"},
        {LinkPhase::Blocked, air(W::Off), P::FactoryPaired, "blocked-cable"},
        {LinkPhase::Blocked, air(W::Waiting), P::FactoryPaired, nullptr},
        {LinkPhase::Blocked, air(W::Connecting), P::WirelessConnecting, nullptr}, // someone else's
        {LinkPhase::WaitingUsb, pairing(""), P::WirelessPairing, "wireless-pairing"},
        {LinkPhase::WaitingUsb, pairing("042137"), P::WirelessPairing, "wireless-passkey"},
        {LinkPhase::Connecting, air(W::Waiting), P::Connecting, nullptr},
        {LinkPhase::Connecting, air(W::Connecting), P::Connecting, nullptr},
        {LinkPhase::WaitingTrust, air(W::Waiting), P::WaitingTrust, nullptr},
        {LinkPhase::WaitingTrust, air(W::Connecting), P::WirelessConnecting, nullptr}, // someone else's phone charging
        {LinkPhase::Failed, air(W::Waiting), P::Failed, nullptr},
        {LinkPhase::Failed, air(W::Connecting), P::WirelessConnecting, nullptr},
    };
    for (const auto& [cable, wireless, page, shot] : pages) {
        const AppUi::Frame f = show(cable, wireless);
        CHECK(f.page && f.page_kind == page);
        if (shot) save_shot(std::string("page-") + shot, f, x.w, x.h);
    }
    {
        Harness big(1920, 1040);
        big.ui.set_wireless(air(W::Waiting));
        save_shot("page-wireless-waiting-1920x1040", big.settle(), big.w, big.h);
    }

    {
        // The car's own Bluetooth knows phones: said before the user picks one.
        WirelessStatus s = pairing("");
        s.phone = "小红的 iPhone、小明的 iPhone";
        save_shot("page-wireless-pairing-known", show(LinkPhase::WaitingUsb, s), x.w, x.h);
        Harness big(1920, 1040);
        big.ui.set_blocked_phone("小红的 iPhone");
        big.ui.set_phase(LinkPhase::Blocked);
        save_shot("page-blocked-cable-1920x1040", big.settle(), big.w, big.h);
        big.ui.set_car_name("一辆名字特别特别特别长的特斯拉 Model 3 Performance");
        big.t += 1000;
        CHECK(big.ui.prepare(big.w, big.h, false, big.t).page_changed);
        save_shot("page-blocked-cable-long-name", big.settle(), big.w, big.h);
    }
    {
        // No access point right after pairing is not the Bluetooth's fault: no message about that.
        show(LinkPhase::WaitingUsb, pairing("042137"));
        x.ui.set_wireless(trouble(I::Hotspot));
        x.t = now_ms();
        const AppUi::Frame with = x.settle();
        x.t += 5000; // a message would be over by now and change the page
        CHECK(with.page_kind == P::WirelessUnavailable && !x.ui.prepare(x.w, x.h, false, x.t).page_changed);
    }

    {
        // Calling the phone at the user's request: one call per tap, and an answer in any case.
        const auto label = [&](const char* shot) { save_shot(shot, x.settle(), x.w, x.h); };
        show(LinkPhase::WaitingUsb, air(W::Waiting));
        const RectF at = x.find(Hit::ConnectWireless, 0);
        CHECK(at.w >= 100 && at.h >= 48);
        x.tap(Hit::ConnectWireless);
        CHECK(x.connects == 1);
        label("page-wireless-calling");
        const RectF now = x.find(Hit::ConnectWireless, 0);
        CHECK(now.x == at.x && now.y == at.y);
        x.tap(Hit::ConnectWireless);
        CHECK(x.connects == 1);
        x.ui.call_unanswered();
        x.t = now_ms();
        label("page-wireless-unanswered");
        x.tap(Hit::ConnectWireless);
        CHECK(x.connects == 2);
        show(LinkPhase::WaitingUsb, trouble(I::BluetoothStarting)); // something else came up: that is the answer
        CHECK(x.find(Hit::ConnectWireless, 0).w == 0);
        show(LinkPhase::WaitingUsb, air(W::Waiting));
        x.ui.call_unanswered(); // of a call nobody asked for
        x.t = now_ms() + 100;
        CHECK(!x.ui.prepare(x.w, x.h, false, x.t).page_changed);
        x.tap(Hit::ConnectWireless);
        CHECK(x.connects == 3);
        x.ui.call_unanswered();
        // Adding a phone while the Bluetooth is not ready.
        WirelessStatus s = pairing("");
        s.issue = I::BluetoothStarting;
        CHECK(show(LinkPhase::WaitingUsb, s).page_kind == P::WirelessPairing && x.find(Hit::PairWireless, 0).w > 0);
        x.t += 8000;
        label("page-wireless-pairing-bluetooth");
        x.tap(Hit::OpenSettings);
        label("drawer-pairing-bluetooth");
        x.tap(Hit::Done);
    }

    // The page itself offers to add a phone, and to stop again.
    x.ui.set_phones({{"小明的 iPhone", "A", ""}}, "");
    show(LinkPhase::WaitingUsb, air(W::NoPhone));
    x.tap(Hit::PairWireless, 1);
    show(LinkPhase::WaitingUsb, pairing(""));
    x.tap(Hit::PairWireless, 0);
    CHECK((x.pairing == std::vector<bool>{true, false}));
    x.pairing.clear();
    show(LinkPhase::WaitingUsb, air(W::NoPhone));

    // Wired only: nothing about wireless phones to add. Choosing the other mode saves at once and
    // goes on with the guide for the first phone.
    show(LinkPhase::WaitingUsb, air(W::Off));
    x.tap(Hit::OpenSettings);
    CHECK(x.find(Hit::PairWireless, 1).w == 0);
    CHECK(x.find(Hit::Connection, 0).w >= 60 && x.find(Hit::Connection, 1).h >= 48);
    save_shot("drawer-wired-only", x.settle(), x.w, x.h);
    x.tap(Hit::Connection, 1);
    save_shot("drawer-prefer-wired-draft", x.settle(), x.w, x.h);
    x.result = ApplyResult::Applied;
    x.tap(Hit::Apply);
    CHECK(x.applied.size() == 1 && x.applied[0].connection == ConnectionMode::PreferWired);
    CHECK(x.settle().panel);

    x.ui.set_wireless(air(W::NoPhone));
    x.settle();
    save_shot("drawer-guide", x.settle(), x.w, x.h);
    x.tap(Hit::PairWireless, 1); // right below the choice
    CHECK(x.pairing == std::vector<bool>{true});
    x.ui.set_wireless(pairing(""));
    x.settle();
    save_shot("drawer-pairing", x.settle(), x.w, x.h);
    x.ui.set_wireless(pairing("042137"));
    save_shot("drawer-passkey", x.settle(), x.w, x.h);
    x.tap(Hit::PairWireless, 0);
    CHECK((x.pairing == std::vector<bool>{true, false}));

    // On the cable, without a wireless pairing yet: offered for this phone.
    x.ui.set_wireless(air(W::NoPhone));
    x.ui.set_phones({{"小明的 iPhone", "A", ""}}, "A");
    x.ui.set_session(true, "小明的 iPhone", 60, LinkKind::Wired);
    x.settle();
    save_shot("drawer-add-this-phone", x.settle(), x.w, x.h);

    // In a wireless session: the wireless pairing cannot be forgotten, the cable one can.
    x.ui.set_wireless(air(W::Connecting));
    x.ui.set_phones(phones, "", "bt:11:22:33:44:55:66");
    x.ui.set_session(true, "小明的 iPhone", 60, LinkKind::Wireless);
    x.video = true;
    x.settle();
    CHECK(x.find(Hit::PairWireless, 1).w == 0);
    x.drag(x.find(Hit::Size, 4).cx(), 800, 100);
    x.tap(Hit::TogglePhone, 0);
    CHECK(x.find(Hit::ForgetWired, 0).w > 0 && x.find(Hit::ForgetWireless, 0).w == 0 && x.find(Hit::ForgetAll, 0).w == 0);
    save_shot("drawer-phone-wireless", x.settle(), x.w, x.h);
    // Merely plugged in, e.g. to charge: that one cannot go either.
    x.ui.set_phones(phones, "A", "bt:11:22:33:44:55:66");
    x.settle();
    CHECK(x.find(Hit::ForgetWired, 0).w == 0);
    x.ui.set_phones(phones, "", "bt:11:22:33:44:55:66");
    x.settle();
    x.tap(Hit::TogglePhone, 0);
    x.drag(x.find(Hit::Size, 4).cx(), 300, 1000);
    // Wired only ends it, so not during a call.
    x.ui.set_in_call(true);
    x.settle();
    x.tap(Hit::Connection, 0);
    x.tap(Hit::Apply);
    CHECK(x.applied.size() == 1);
    x.ui.set_in_call(false);
    save_shot("drawer-leave-wireless", x.settle(), x.w, x.h);
    // New picture settings reconnect it, which takes longer than over the cable.
    x.tap(Hit::Connection, 1);
    x.tap(Hit::Size, 1);
    x.result = ApplyResult::Restarting;
    x.tap(Hit::Apply);
    CHECK(x.applied.size() == 2 && x.applied[1].size_level == 1);
    x.ui.set_session(false, "", 60);
    x.ui.set_wireless(air(W::Waiting));
    x.video = false;
    x.t = now_ms();
    CHECK(x.settle().page_kind == P::Applying);
    x.t += 15000;
    CHECK(x.settle().page_kind == P::Applying);
    x.t += 31000;
    CHECK(x.settle().page_kind == P::WaitingAny);
    std::printf("[PASS] test_connection_mode\n");
}

void test_ui_language() {
    Harness x(1920, 1040);
    x.result = ApplyResult::Applied;
    x.settle();
    x.ui.open_panel();
    x.settle();
    CHECK(x.find(Hit::Language, 0).w > 0 && x.find(Hit::Language, 1).w > 0);
    x.tap(Hit::Language, 1);
    x.tap(Hit::Apply);
    CHECK(x.applied.size() == 1 && x.applied.back().english);
    CHECK(x.ui.english());
    save_shot("drawer-english", x.settle(), x.w, x.h);
    x.tap(Hit::Done);
    save_shot("page-english", x.settle(), x.w, x.h);
    x.tap(Hit::OpenSettings);
    // The English drawer remains fully interactive and can switch back.
    x.tap(Hit::Language, 0);
    x.tap(Hit::Apply);
    CHECK(x.applied.size() == 2 && !x.applied.back().english);
    CHECK(!x.ui.english());
    std::printf("[PASS] test_ui_language\n");
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1) g_shots = argv[1];
    test_settings_store();
    test_phone_book();
    test_phone_book_joins_links();
    test_display_layout_and_info();
    test_font_prefers_simplified();
    test_touch_router();
    test_reverse_restore();
    test_waiting_page();
    test_drawer();
    test_drawer_over_video();
    test_short_lived_messages();
    test_connection_mode();
    test_ui_language();
    test_alert();
    test_slow_wifi_note();
    test_switch_wifi_on();
    std::printf("ALL UI UNIT TESTS PASSED!\n");
    return 0;
}
