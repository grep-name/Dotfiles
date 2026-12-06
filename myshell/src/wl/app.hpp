#pragma once
#include <EGL/egl.h>
#include <functional>
#include <string>
#include <vector>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "../core/gfx.hpp"

struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;
struct ext_session_lock_manager_v1;
struct zwp_idle_inhibit_manager_v1;
struct wp_cursor_shape_manager_v1;
struct wp_cursor_shape_device_v1;
struct wl_egl_window;

struct Output {
    wl_output* output = nullptr;
    uint32_t global = 0;
    std::string name;
    int scale = 1;
    int width = 0, height = 0; // mode size in device px
};

class Surface {
public:
    virtual ~Surface();
    wl_surface* surface() const { return surface_; }
    int width() const { return w_; }
    int height() const { return h_; }

    void redraw();          // draw on the next loop turn (or next frame, if one is pending)
    void animate(bool on);  // keep drawing every frame while on

    virtual void paint(Painter& p) = 0;
    virtual void pointerMotion(double, double) {}
    virtual void pointerLeave() {}
    virtual void pointerButton(uint32_t /*button*/, bool /*pressed*/) {}
    virtual void scroll(double /*dy*/) {}
    virtual void key(xkb_keysym_t, const std::string& /*utf8*/, uint32_t /*mods*/) {}
    virtual void keyboardFocus(bool) {}
    // wp_cursor_shape_device_v1 shape shown over this surface (1 = default arrow).
    virtual uint32_t cursorShape() const { return 1; }

protected:
    void createSurface();
    void resize(int w, int h, int scale);
    void destroySurface();

    wl_surface* surface_ = nullptr;
    wl_egl_window* window_ = nullptr;
    EGLSurface egl_ = EGL_NO_SURFACE;
    int w_ = 0, h_ = 0, scale_ = 1;
    bool configured_ = false;

private:
    void render();
    static void onFrame(void*, wl_callback*, uint32_t);
public:
    static void onFrameThunk(void* d, wl_callback* c, uint32_t t) { onFrame(d, c, t); }
private:
    wl_callback* frame_ = nullptr;
    bool queued_ = false, dirty_ = false, animating_ = false, rendering_ = false;
};

struct LayerConfig {
    int layer = 2;           // 0 background, 1 bottom, 2 top, 3 overlay
    uint32_t anchor = 0;     // ZWLR_LAYER_SURFACE_V1_ANCHOR_* bits
    int width = 0, height = 0;
    int exclusive = 0;
    int margin[4] = {0, 0, 0, 0}; // top right bottom left
    int keyboard = 0;        // 0 none, 1 exclusive, 2 on demand
    std::string ns = "myshell";
    Output* output = nullptr;
    bool inputPassthrough = false; // empty input region
    int inputHeight = 0;     // >0: only the top inputHeight px take input
};

class LayerSurface : public Surface {
public:
    explicit LayerSurface(LayerConfig cfg);
    ~LayerSurface() override;
    void show();
    void hide();
    bool visible() const { return layer_ != nullptr; }
    Output* output() const { return cfg_.output; }
    void setExclusive(int px);
    std::function<void()> onClosed;

protected:
    LayerConfig cfg_;
    zwlr_layer_surface_v1* layer_ = nullptr;
public:
    static void onConfigure(void*, zwlr_layer_surface_v1*, uint32_t, uint32_t, uint32_t);
    static void onLayerClosed(void*, zwlr_layer_surface_v1*);
};

class App {
public:
    static App& get();
    bool connect();
    wl_display* display() const { return display_; }
    wl_compositor* compositor() const { return compositor_; }
    zwlr_layer_shell_v1* layerShell() const { return layerShell_; }
    ext_session_lock_manager_v1* lockManager() const { return lockManager_; }
    zwp_idle_inhibit_manager_v1* idleInhibit() const { return idleInhibit_; }
    std::vector<Output*>& outputs() { return outputs_; }
    void roundtrip() { wl_display_roundtrip(display_); }

    std::function<void(Output*)> onOutputAdded;
    std::function<void(Output*)> onOutputRemoved;

    // input plumbing (used by listeners)
    void setCursor(uint32_t serial);
    Surface* pointerFocus = nullptr;
    Surface* keyboardFocus = nullptr;
    double px = 0, py = 0;
    xkb_context* xkb = nullptr;
    xkb_keymap* keymap = nullptr;
    xkb_state* xkbState = nullptr;
    wl_seat* seat = nullptr;
    wl_pointer* pointer = nullptr;
    wl_keyboard* keyboard = nullptr;
    wp_cursor_shape_device_v1* cursorDevice = nullptr;
    int repeatRate = 25, repeatDelay = 600;
    int repeatTimer = 0;
    uint32_t repeatKey = 0;
    void handleKey(uint32_t key, bool pressed);

private:
    wl_display* display_ = nullptr;
    wl_registry* registry_ = nullptr;
    wl_compositor* compositor_ = nullptr;
    zwlr_layer_shell_v1* layerShell_ = nullptr;
    ext_session_lock_manager_v1* lockManager_ = nullptr;
    zwp_idle_inhibit_manager_v1* idleInhibit_ = nullptr;
    wp_cursor_shape_manager_v1* cursorShape_ = nullptr;
    std::vector<Output*> outputs_;
public:
    static void onGlobal(void*, wl_registry*, uint32_t, const char*, uint32_t);
    static void onGlobalRemove(void*, wl_registry*, uint32_t);
    friend struct Listeners;
};

Surface* surfaceFrom(wl_surface* s);
