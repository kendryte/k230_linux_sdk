/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Open-vocabulary keyword spotting demo (开放词汇关键词唤醒), Chinese and
 * English. See README.md next to the program.
 */
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>

#include <dirent.h>
#include <getopt.h>
#include <unistd.h>

#include "lvgl/lvgl.h"
#include "lvgl/driver_backends.h"
#include "lvgl/simulator_settings.h"

#include "app.h"
#include "audio.h"

extern "C" simulator_settings_t settings; // the K230 backend reads the rotation from it

namespace {

// Largest UI on a big screen (HDMI); it is centred there.
constexpr int UI_MAX_W = 1280, UI_MAX_H = 720;
const char *DEFAULT_FONT = "/usr/lib/fonts/SourceHanSansSC-Normal-Min.ttf";

volatile sig_atomic_t g_stop = 0;

void on_signal(int)
{
    g_stop = 1;
}

uint32_t tick_ms()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

// Native resolution of the connected display, read from sysfs before LVGL
// opens the DRM device: the rotation has to be chosen before that.
std::optional<std::pair<int, int>> panel_size()
{
    const std::string base = "/sys/class/drm/";
    DIR *d = opendir(base.c_str());
    if (!d)
        return std::nullopt;
    std::optional<std::pair<int, int>> size;
    while (struct dirent *e = readdir(d)) {
        std::string conn = base + e->d_name + "/";
        std::string status, mode;
        std::ifstream st(conn + "status"), modes(conn + "modes");
        if (!(st >> status) || status != "connected" || !(modes >> mode))
            continue;
        int w = 0, h = 0;
        if (sscanf(mode.c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
            size = std::make_pair(w, h);
            break;
        }
    }
    closedir(d);
    return size;
}

// How raw touch coordinates become screen coordinates: optionally swap the
// two axes, then scale each onto the screen, optionally mirrored.
struct TouchMap {
    bool backend = true; // leave it to the K230 LVGL backend
    bool swap = false, invx = false, invy = false;
};

std::optional<TouchMap> parse_touch_map(const std::string &spec)
{
    TouchMap m;
    if (spec == "lvgl")
        return m;
    m.backend = false;
    if (spec == "none")
        return m;
    std::istringstream ss(spec);
    std::string flag;
    while (std::getline(ss, flag, ',')) {
        if (flag == "swap")
            m.swap = true;
        else if (flag == "invx")
            m.invx = true;
        else if (flag == "invy")
            m.invy = true;
        else
            return std::nullopt;
    }
    return m;
}

TouchMap g_touch_map;

// Applies g_touch_map to every touch panel. evdev devices are discovered
// asynchronously and may come and go, so this runs on a timer and simply
// re-applies the (idempotent) settings; a mouse is recognised by the cursor
// the backend gives it and left alone.
void touch_map_cb(lv_timer_t *)
{
    static std::set<lv_indev_t *> seen;
    lv_display_t *disp = lv_display_get_default();
    int w = lv_display_get_horizontal_resolution(disp);
    int h = lv_display_get_vertical_resolution(disp);
    const TouchMap &m = g_touch_map;
    for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER || lv_indev_get_cursor(in))
            continue;
        lv_evdev_set_swap_axes(in, m.swap);
        lv_evdev_set_calibration(in, m.invx ? w - 1 : 0, m.invy ? h - 1 : 0, m.invx ? 0 : w - 1,
                                 m.invy ? 0 : h - 1);
        if (seen.insert(in).second)
            printf("touch map:%s%s%s%s\n", m.swap ? " swap" : "", m.invx ? " invx" : "",
                   m.invy ? " invy" : "", !m.swap && !m.invx && !m.invy ? " none" : "");
    }
}

// LVGL's view of touches, for checking that a tap lands where it should.
void touch_debug_cb(lv_timer_t *)
{
    static bool was_pressed = false;
    for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER)
            continue;
        bool pressed = lv_indev_get_state(in) == LV_INDEV_STATE_PRESSED;
        if (pressed || was_pressed) {
            lv_point_t p;
            lv_indev_get_point(in, &p);
            printf("touch %s (%d, %d)\n", pressed ? "down" : "up", (int)p.x, (int)p.y);
        }
        was_pressed = pressed;
        break;
    }
}

// Directory of this program, with a trailing '/': models, assets and the
// enroll files are installed next to it.
std::string program_dir()
{
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0)
        return "./";
    buf[n] = 0;
    std::string p(buf);
    return p.substr(0, p.rfind('/') + 1);
}

void usage(const char *prog)
{
    printf("Usage: %s [options]\n"
           "  -l zh|en     start language (default: last used, else Chinese)\n"
           "  -d DIR       model / asset / enroll directory (default: the program's)\n"
           "  -c DEVICE    ALSA capture device (default: \"default\")\n"
           "  -p DEVICE    ALSA playback device (default: \"default\")\n"
           "  -g GAIN      microphone gain, linear (default 1.0)\n"
           "  -s SOUND     wake-up prompt: chime, none or a 16 kHz wav (default chime)\n"
           "  -r ROTATION  screen rotation: auto, 0, 90, 180 or 270 (default auto:\n"
           "               a portrait panel is turned 90 degrees and used in landscape)\n"
           "  -t MAP       touch mapping: auto, lvgl, none, or flags swap,invx,invy\n"
           "               (default auto: corrected for the 480x800 MIPI LCD touch\n"
           "               panels at every rotation, the LVGL backend's otherwise)\n"
           "  -f FONT      CJK TrueType font (default %s)\n"
           "  -T           print every touch as LVGL sees it\n"
           "  -h           this help\n",
           prog, DEFAULT_FONT);
}

} // namespace

int main(int argc, char **argv)
{
    AppOptions opt;
    opt.root = program_dir();
    opt.font = DEFAULT_FONT;
    std::string capture = "default", playback = "default";
    double gain = 1.0;
    std::string rotation = "auto";
    std::string touch_spec = "auto";
    bool touch_debug = false;

    int c;
    while ((c = getopt(argc, argv, "l:d:c:p:g:s:r:t:f:Th")) != -1) {
        switch (c) {
        case 'l':
            opt.lang = optarg;
            if (!kws::lang_from_code(opt.lang)) {
                fprintf(stderr, "unknown language %s (zh or en)\n", optarg);
                return 1;
            }
            break;
        case 'd':
            opt.root = optarg;
            if (opt.root.empty() || opt.root.back() != '/')
                opt.root += '/';
            break;
        case 'c':
            capture = optarg;
            break;
        case 'p':
            playback = optarg;
            break;
        case 'g':
            gain = atof(optarg);
            break;
        case 's':
            opt.wake_sound = optarg;
            break;
        case 'r':
            rotation = optarg;
            break;
        case 't':
            touch_spec = optarg;
            break;
        case 'f':
            opt.font = optarg;
            break;
        case 'T':
            touch_debug = true;
            break;
        default:
            usage(argv[0]);
            return c == 'h' ? 0 : 1;
        }
    }
    // The layout works either way up, but the UI is meant for landscape: on a
    // portrait panel (the 480x800 MIPI LCDs) the display plane is turned 90
    // degrees. The K230 LVGL backend rotates the DRM plane in hardware and,
    // when the touch panel is discovered, swaps and calibrates its axes for
    // the same rotation, so both follow settings.rotation.
    auto size = panel_size();
    bool portrait = size && size->first < size->second;
    if (rotation == "auto") {
        if (size)
            printf("panel %dx%d\n", size->first, size->second);
        else
            fprintf(stderr, "panel size unknown, not rotating; use -r 90 on a portrait panel\n");
        rotation = portrait ? "90" : "0";
    }
    if (rotation == "0")
        settings.rotation = LV_DISPLAY_ROTATION_0;
    else if (rotation == "90")
        settings.rotation = LV_DISPLAY_ROTATION_90;
    else if (rotation == "180")
        settings.rotation = LV_DISPLAY_ROTATION_180;
    else if (rotation == "270")
        settings.rotation = LV_DISPLAY_ROTATION_270;
    else {
        fprintf(stderr, "rotation must be auto, 0, 90, 180 or 270\n");
        return 1;
    }
    printf("rotation %s\n", rotation.c_str());

    // The touch controller of the 480x800 MIPI LCDs (ft5x06) does not report
    // in the panel's own pixel orientation: its x axis runs mirrored against
    // the pixels, y does not. The K230 LVGL backend maps the touch for the
    // rotation as if the two agreed, so every rotation comes out wrong (at 90
    // degrees the top right "保守" button hit "清空全部" in the bottom right).
    // Composing the rotation with that one mirror gives the table below; 90
    // and 270 were confirmed by tap tests on an 01studio board. A landscape
    // panel (or HDMI) keeps the backend's mapping, and -t overrides either.
    if (touch_spec == "auto") {
        if (!portrait)
            touch_spec = "lvgl";
        else if (rotation == "0")
            touch_spec = "invx";
        else if (rotation == "90")
            touch_spec = "swap";
        else if (rotation == "180")
            touch_spec = "invy";
        else
            touch_spec = "swap,invx,invy"; // 270
    }
    if (auto m = parse_touch_map(touch_spec)) {
        g_touch_map = *m;
    } else {
        fprintf(stderr, "touch map must be auto, lvgl, none or flags swap,invx,invy\n");
        return 1;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    Microphone mic;
    Speaker speaker;
    try {
        mic.open(capture, kws::SAMPLE_RATE, kws::CHUNK);
        mic.set_gain(gain);
    } catch (const std::exception &e) {
        fprintf(stderr, "microphone: %s\n", e.what());
        return 1;
    }
    if (opt.wake_sound != "none") {
        try {
            speaker.open(playback, kws::SAMPLE_RATE);
        } catch (const std::exception &e) {
            fprintf(stderr, "wake sound disabled: %s\n", e.what());
        }
    }

    // DRM display + evdev touch; lv_init() is called inside.
    if (k230_driver_init(nullptr, 0) < 0) {
        fprintf(stderr, "display init failed\n");
        return 1;
    }
    lv_tick_set_cb(tick_ms);
    if (!g_touch_map.backend) {
        touch_map_cb(nullptr); // devices found during init get it before the first frame
        lv_timer_create(touch_map_cb, 500, nullptr);
    }
    if (touch_debug)
        lv_timer_create(touch_debug_cb, 20, nullptr);

    lv_display_t *disp = lv_display_get_default();
    int sw = lv_display_get_horizontal_resolution(disp);
    int sh = lv_display_get_vertical_resolution(disp);
    int cap_w = sw >= sh ? UI_MAX_W : UI_MAX_H, cap_h = sw >= sh ? UI_MAX_H : UI_MAX_W;
    int w = std::min(sw, cap_w), h = std::min(sh, cap_h);
    printf("screen %dx%d, UI %dx%d\n", sw, sh, w, h);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0F1318), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *root = lv_obj_create(scr);
    lv_obj_set_size(root, w, h);
    lv_obj_center(root);

    int ret = 0;
    try {
        App app(opt, mic, speaker, root, w, h);
        printf("Open-KWS ready.\n");
        fflush(stdout);
        while (!g_stop) {
            app.tick();
            uint32_t idle = lv_timer_handler();
            // Never sleep through a chunk: audio arrives every 160 ms and the
            // detector should see it promptly.
            usleep(std::min<uint32_t>(idle, 10) * 1000);
        }
        printf("user stop\n");
    } catch (const std::exception &e) {
        fprintf(stderr, "open_kws: %s\n", e.what());
        ret = 1;
    }
    speaker.close();
    mic.close();
    return ret;
}
