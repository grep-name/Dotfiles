#include "app.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-egl.h>

#include "../core/loop.hpp"
#include "cursor-shape-v1-client-protocol.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#define namespace name_space
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

Surface* surfaceFrom(wl_surface* s) {
    return s ? static_cast<Surface*>(wl_surface_get_user_data(s)) : nullptr;
}

// ---------------- Surface ----------------

Surface::~Surface() { destroySurface(); }

void Surface::createSurface() {
    surface_ = wl_compositor_create_surface(App::get().compositor());
    wl_surface_set_user_data(surface_, this);
}

void Surface::destroySurface() {
    auto& app = App::get();
    if (app.pointerFocus == this) app.pointerFocus = nullptr;
    if (app.keyboardFocus == this) app.keyboardFocus = nullptr;
    if (frame_) wl_callback_destroy(frame_), frame_ = nullptr;
    if (egl_ != EGL_NO_SURFACE) {
        eglMakeCurrent(gfx::display(), EGL_NO_SURFACE, EGL_NO_SURFACE, gfx::context());
        eglDestroySurface(gfx::display(), egl_);
        egl_ = EGL_NO_SURFACE;
    }
    if (window_) wl_egl_window_destroy(window_), window_ = nullptr;
    if (surface_) wl_surface_destroy(surface_), surface_ = nullptr;
    configured_ = false;
    queued_ = dirty_ = false;
}

void Surface::resize(int w, int h, int scale) {
    w_ = w, h_ = h, scale_ = scale;
    wl_surface_set_buffer_scale(surface_, scale);
    if (!window_) {
        window_ = wl_egl_window_create(surface_, w * scale, h * scale);
        egl_ = eglCreateWindowSurface(gfx::display(), gfx::config(), reinterpret_cast<EGLNativeWindowType>(window_), nullptr);
        eglMakeCurrent(gfx::display(), egl_, egl_, gfx::context());
        eglSwapInterval(gfx::display(), 0); // never block the loop; frame callbacks pace us
    } else {
        wl_egl_window_resize(window_, w * scale, h * scale, 0, 0);
    }
    configured_ = true;
    redraw();
}

void Surface::redraw() {
    dirty_ = true;
    // While painting, or while a frame is pending, the frame callback will
    // pick this up; scheduling another render here would stack callbacks.
    if (frame_ || queued_ || rendering_) return;
    queued_ = true;
    Loop::get().defer([this] { render(); });
}

void Surface::animate(bool on) {
    animating_ = on;
    if (on && !rendering_) redraw();
}

static const wl_callback_listener kFrameListener = {Surface::onFrameThunk};

void Surface::onFrame(void* data, wl_callback* cb, uint32_t) {
    auto* s = static_cast<Surface*>(data);
    wl_callback_destroy(cb);
    s->frame_ = nullptr;
    if (s->dirty_ || s->animating_) s->render();
}

void Surface::render() {
    queued_ = false;
    if (!configured_ || egl_ == EGL_NO_SURFACE) return;
    dirty_ = false;
    eglMakeCurrent(gfx::display(), egl_, egl_, gfx::context());
    Painter p;
    p.begin(w_, h_, scale_);
    rendering_ = true;
    paint(p);
    rendering_ = false;
    p.flushGlyphs();
    if (frame_) wl_callback_destroy(frame_);
    frame_ = wl_surface_frame(surface_);
    wl_callback_add_listener(frame_, &kFrameListener, this);
    eglSwapBuffers(gfx::display(), egl_);
}

// ---------------- LayerSurface ----------------

static const zwlr_layer_surface_v1_listener kLayerListener = {LayerSurface::onConfigure, LayerSurface::onLayerClosed};

LayerSurface::LayerSurface(LayerConfig cfg) : cfg_(std::move(cfg)) {}
LayerSurface::~LayerSurface() { hide(); }

void LayerSurface::show() {
    if (layer_) return;
    createSurface();
    layer_ = zwlr_layer_shell_v1_get_layer_surface(App::get().layerShell(), surface_,
                                                   cfg_.output ? cfg_.output->output : nullptr,
                                                   static_cast<uint32_t>(cfg_.layer), cfg_.ns.c_str());
    zwlr_layer_surface_v1_set_anchor(layer_, cfg_.anchor);
    zwlr_layer_surface_v1_set_size(layer_, cfg_.width, cfg_.height);
    zwlr_layer_surface_v1_set_exclusive_zone(layer_, cfg_.exclusive);
    zwlr_layer_surface_v1_set_margin(layer_, cfg_.margin[0], cfg_.margin[1], cfg_.margin[2], cfg_.margin[3]);
    zwlr_layer_surface_v1_set_keyboard_interactivity(layer_, static_cast<uint32_t>(cfg_.keyboard));
    zwlr_layer_surface_v1_add_listener(layer_, &kLayerListener, this);
    if (cfg_.inputPassthrough || cfg_.inputHeight > 0) {
        wl_region* region = wl_compositor_create_region(App::get().compositor());
        if (cfg_.inputHeight > 0) wl_region_add(region, 0, 0, 100000, cfg_.inputHeight);
        wl_surface_set_input_region(surface_, region);
        wl_region_destroy(region);
    }
    wl_surface_commit(surface_);
}

void LayerSurface::hide() {
    if (!layer_) return;
    zwlr_layer_surface_v1_destroy(layer_);
    layer_ = nullptr;
    destroySurface();
}

void LayerSurface::setExclusive(int px) {
    cfg_.exclusive = px;
    if (layer_) {
        zwlr_layer_surface_v1_set_exclusive_zone(layer_, px);
        wl_surface_commit(surface_);
    }
}

void LayerSurface::onConfigure(void* data, zwlr_layer_surface_v1* l, uint32_t serial, uint32_t w, uint32_t h) {
    auto* s = static_cast<LayerSurface*>(data);
    zwlr_layer_surface_v1_ack_configure(l, serial);
    const int scale = s->cfg_.output ? s->cfg_.output->scale : 1;
    s->resize(w ? int(w) : s->cfg_.width, h ? int(h) : s->cfg_.height, scale);
}

void LayerSurface::onLayerClosed(void* data, zwlr_layer_surface_v1*) {
    auto* s = static_cast<LayerSurface*>(data);
    Loop::get().defer([s] {
        s->hide();
        if (s->onClosed) s->onClosed();
    });
}

// ---------------- listeners ----------------

struct Listeners {
    static void outGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
    static void outMode(void* d, wl_output*, uint32_t flags, int32_t w, int32_t h, int32_t) {
        if (flags & WL_OUTPUT_MODE_CURRENT) static_cast<Output*>(d)->width = w, static_cast<Output*>(d)->height = h;
    }
    static void outDone(void* d, wl_output*) {
        auto* o = static_cast<Output*>(d);
        auto& app = App::get();
        if (o->name.empty()) o->name = "output-" + std::to_string(o->global);
        static std::vector<Output*> announced;
        if (std::find(announced.begin(), announced.end(), o) == announced.end()) {
            announced.push_back(o);
            if (app.onOutputAdded) Loop::get().defer([o, &app] { if (app.onOutputAdded) app.onOutputAdded(o); });
        }
    }
    static void outScale(void* d, wl_output*, int32_t s) { static_cast<Output*>(d)->scale = s; }
    static void outName(void* d, wl_output*, const char* n) { static_cast<Output*>(d)->name = n; }
    static void outDesc(void*, wl_output*, const char*) {}

    static void ptrEnter(void*, wl_pointer*, uint32_t serial, wl_surface* s, wl_fixed_t x, wl_fixed_t y) {
        auto& app = App::get();
        app.pointerFocus = surfaceFrom(s);
        app.px = wl_fixed_to_double(x), app.py = wl_fixed_to_double(y);
        app.setCursor(serial);
        if (app.pointerFocus) app.pointerFocus->pointerMotion(app.px, app.py);
    }
    static void ptrLeave(void*, wl_pointer*, uint32_t, wl_surface*) {
        auto& app = App::get();
        if (app.pointerFocus) app.pointerFocus->pointerLeave();
        app.pointerFocus = nullptr;
    }
    static void ptrMotion(void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        auto& app = App::get();
        app.px = wl_fixed_to_double(x), app.py = wl_fixed_to_double(y);
        if (app.pointerFocus) app.pointerFocus->pointerMotion(app.px, app.py);
    }
    static void ptrButton(void*, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t state) {
        auto& app = App::get();
        if (app.pointerFocus) app.pointerFocus->pointerButton(button, state == WL_POINTER_BUTTON_STATE_PRESSED);
    }
    static void ptrAxis(void*, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t v) {
        auto& app = App::get();
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL && app.pointerFocus) app.pointerFocus->scroll(wl_fixed_to_double(v));
    }
    static void ptrFrame(void*, wl_pointer*) {}
    static void ptrSource(void*, wl_pointer*, uint32_t) {}
    static void ptrStop(void*, wl_pointer*, uint32_t, uint32_t) {}
    static void ptrDiscrete(void*, wl_pointer*, uint32_t, int32_t) {}

    static void kbKeymap(void*, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size) {
        auto& app = App::get();
        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
        char* map = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
        close(fd);
        if (map == MAP_FAILED) return;
        if (app.xkbState) xkb_state_unref(app.xkbState);
        if (app.keymap) xkb_keymap_unref(app.keymap);
        app.keymap = xkb_keymap_new_from_string(app.xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        munmap(map, size);
        app.xkbState = app.keymap ? xkb_state_new(app.keymap) : nullptr;
    }
    static void kbEnter(void*, wl_keyboard*, uint32_t, wl_surface* s, wl_array*) {
        auto& app = App::get();
        app.keyboardFocus = surfaceFrom(s);
        if (app.keyboardFocus) app.keyboardFocus->keyboardFocus(true);
    }
    static void kbLeave(void*, wl_keyboard*, uint32_t, wl_surface*) {
        auto& app = App::get();
        if (app.repeatTimer) Loop::get().cancelTimer(app.repeatTimer), app.repeatTimer = 0;
        if (app.keyboardFocus) app.keyboardFocus->keyboardFocus(false);
        app.keyboardFocus = nullptr;
    }
    static void kbKey(void*, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t state) {
        App::get().handleKey(key, state == WL_KEYBOARD_KEY_STATE_PRESSED);
    }
    static void kbMods(void*, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
        auto& app = App::get();
        if (app.xkbState) xkb_state_update_mask(app.xkbState, dep, lat, lock, 0, 0, group);
    }
    static void kbRepeat(void*, wl_keyboard*, int32_t rate, int32_t delay) {
        App::get().repeatRate = rate, App::get().repeatDelay = delay;
    }

    static void seatCaps(void*, wl_seat* seat, uint32_t caps);
    static void seatName(void*, wl_seat*, const char*) {}
};

static const wl_output_listener kOutputListener = {Listeners::outGeometry, Listeners::outMode, Listeners::outDone,
                                                   Listeners::outScale, Listeners::outName, Listeners::outDesc};
static const wl_pointer_listener kPointerListener = {
    Listeners::ptrEnter, Listeners::ptrLeave, Listeners::ptrMotion, Listeners::ptrButton, Listeners::ptrAxis,
    Listeners::ptrFrame, Listeners::ptrSource, Listeners::ptrStop, Listeners::ptrDiscrete, nullptr, nullptr};
static const wl_keyboard_listener kKeyboardListener = {Listeners::kbKeymap, Listeners::kbEnter, Listeners::kbLeave,
                                                       Listeners::kbKey, Listeners::kbMods, Listeners::kbRepeat};
static const wl_seat_listener kSeatListener = {Listeners::seatCaps, Listeners::seatName};
static const wl_registry_listener kRegistryListener = {App::onGlobal, App::onGlobalRemove};

void Listeners::seatCaps(void*, wl_seat* seat, uint32_t caps) {
    auto& app = App::get();
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app.pointer) {
        app.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(app.pointer, &kPointerListener, nullptr);
        if (app.cursorShape_) app.cursorDevice = wp_cursor_shape_manager_v1_get_pointer(app.cursorShape_, app.pointer);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !app.keyboard) {
        app.keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(app.keyboard, &kKeyboardListener, nullptr);
    }
}

// ---------------- App ----------------

App& App::get() {
    static App app;
    return app;
}

void App::onGlobal(void*, wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
    auto& app = App::get();
    auto bind = [&](const wl_interface* i, uint32_t v) { return wl_registry_bind(reg, name, i, std::min(version, v)); };
    if (!std::strcmp(iface, wl_compositor_interface.name))
        app.compositor_ = static_cast<wl_compositor*>(bind(&wl_compositor_interface, 4));
    else if (!std::strcmp(iface, zwlr_layer_shell_v1_interface.name))
        app.layerShell_ = static_cast<zwlr_layer_shell_v1*>(bind(&zwlr_layer_shell_v1_interface, 4));
    else if (!std::strcmp(iface, ext_session_lock_manager_v1_interface.name))
        app.lockManager_ = static_cast<ext_session_lock_manager_v1*>(bind(&ext_session_lock_manager_v1_interface, 1));
    else if (!std::strcmp(iface, zwp_idle_inhibit_manager_v1_interface.name))
        app.idleInhibit_ = static_cast<zwp_idle_inhibit_manager_v1*>(bind(&zwp_idle_inhibit_manager_v1_interface, 1));
    else if (!std::strcmp(iface, wp_cursor_shape_manager_v1_interface.name))
        app.cursorShape_ = static_cast<wp_cursor_shape_manager_v1*>(bind(&wp_cursor_shape_manager_v1_interface, 1));
    else if (!std::strcmp(iface, wl_seat_interface.name) && !app.seat) {
        app.seat = static_cast<wl_seat*>(bind(&wl_seat_interface, 5));
        wl_seat_add_listener(app.seat, &kSeatListener, nullptr);
    } else if (!std::strcmp(iface, wl_output_interface.name)) {
        auto* o = new Output;
        o->global = name;
        o->output = static_cast<wl_output*>(bind(&wl_output_interface, 4));
        wl_output_add_listener(o->output, &kOutputListener, o);
        app.outputs_.push_back(o);
    }
}

void App::onGlobalRemove(void*, wl_registry*, uint32_t name) {
    auto& app = App::get();
    for (auto it = app.outputs_.begin(); it != app.outputs_.end(); ++it)
        if ((*it)->global == name) {
            Output* o = *it;
            app.outputs_.erase(it);
            if (app.onOutputRemoved) app.onOutputRemoved(o);
            wl_output_release(o->output);
            delete o;
            return;
        }
}

bool App::connect() {
    display_ = wl_display_connect(nullptr);
    if (!display_) return false;
    xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    registry_ = wl_display_get_registry(display_);
    wl_registry_add_listener(registry_, &kRegistryListener, nullptr);
    wl_display_roundtrip(display_);
    wl_display_roundtrip(display_); // output names, seat capabilities
    if (!compositor_ || !gfx::init(display_)) return false;

    // Standard libwayland pattern for an external poll loop: prepare_read
    // before polling, then read_events or cancel_read afterwards. (Calling
    // wl_display_dispatch from the fd callback can block, because EGL reads
    // the same connection, and that would stall the whole loop.)
    auto& loop = Loop::get();
    auto readable = std::make_shared<bool>(false);
    auto prepared = std::make_shared<bool>(false);
    loop.addFd(wl_display_get_fd(display_), POLLIN, [readable](short rev) {
        if (rev & (POLLERR | POLLHUP)) Loop::get().quit();
        *readable = true;
    });
    loop.beforePoll.push_back([this, prepared] {
        while (wl_display_prepare_read(display_) != 0) wl_display_dispatch_pending(display_);
        *prepared = true;
        if (wl_display_flush(display_) < 0 && errno != EAGAIN) Loop::get().quit();
    });
    loop.afterPoll.push_back([this, readable, prepared] {
        if (!*prepared) return;
        *prepared = false;
        pollfd p{wl_display_get_fd(display_), POLLIN, 0};
        if (poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
            if (wl_display_read_events(display_) < 0) Loop::get().quit();
        } else {
            wl_display_cancel_read(display_);
        }
        *readable = false;
        if (wl_display_dispatch_pending(display_) < 0) Loop::get().quit();
    });
    return true;
}

void App::setCursor(uint32_t serial) {
    if (cursorDevice) wp_cursor_shape_device_v1_set_shape(
        cursorDevice, serial, pointerFocus ? pointerFocus->cursorShape() : uint32_t(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT));
}

void App::handleKey(uint32_t key, bool pressed) {
    if (!xkbState) return;
    auto& loop = Loop::get();
    const uint32_t code = key + 8;
    if (!pressed) {
        if (repeatKey == key && repeatTimer) loop.cancelTimer(repeatTimer), repeatTimer = 0;
        return;
    }
    auto deliver = [this, code] {
        if (!keyboardFocus) return;
        const xkb_keysym_t sym = xkb_state_key_get_one_sym(xkbState, code);
        char buf[64] = {};
        xkb_state_key_get_utf8(xkbState, code, buf, sizeof buf);
        uint32_t mods = 0;
        if (xkb_state_mod_name_is_active(xkbState, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= 1;
        if (xkb_state_mod_name_is_active(xkbState, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= 2;
        if (xkb_state_mod_name_is_active(xkbState, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= 4;
        keyboardFocus->key(sym, buf, mods);
    };
    deliver();
    if (repeatTimer) loop.cancelTimer(repeatTimer), repeatTimer = 0;
    if (repeatRate > 0 && xkb_keymap_key_repeats(keymap, code)) {
        repeatKey = key;
        repeatTimer = loop.addTimer(repeatDelay, false, [this, deliver] {
            repeatTimer = Loop::get().addTimer(1000 / repeatRate, true, deliver);
        });
    }
}
