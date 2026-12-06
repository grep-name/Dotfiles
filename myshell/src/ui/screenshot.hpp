#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../wl/app.hpp"
#include "kit.hpp"

// Region / window screenshot picker (Super+Shift+S). The screen is frozen when it
// opens: drag to select a region, click to take the window under the pointer,
// Enter for the whole screen. The result is cropped from the frozen frame and
// copied to the clipboard as PNG.
class Screenshot : public LayerSurface {
public:
    explicit Screenshot(Output* o);
    ~Screenshot() override;
    void start();  // capture the frame, then show the picker
    void cancel();
    bool busy() const { return capturing_ || visible(); }

    void paint(Painter& p) override;
    void pointerMotion(double x, double y) override;
    void pointerLeave() override;
    void pointerButton(uint32_t button, bool pressed) override;
    void key(xkb_keysym_t sym, const std::string& utf8, uint32_t mods) override;
    uint32_t cursorShape() const override;

private:
    struct Win { float x, y, w, h; std::string cls; int order; };
    struct Rect { float x = 0, y = 0, w = 0, h = 0; };

    void loadWindows();
    void frameReady();
    void take(Rect r);
    void finish();
    int windowAt(double x, double y) const;
    Rect selection() const;
    void moveHighlight(Rect r, bool snap = false);
    void paintToolbar(Painter& p, float w);
    void paintLoupe(Painter& p, float w, float h);
    void paintLabel(Painter& p, const Rect& r, const std::string& s, float w, float h);
    std::string hexAt(double x, double y) const;

    Image frame_;        // frozen screen, device px (kept for cropping and colour picking)
    Texture tex_;
    std::vector<Win> wins_;
    kit::Anim fade_, hx_, hy_, hw_, hh_, flash_;
    kit::Hits hits_;
    bool capturing_ = false, closing_ = false, pressed_ = false, dragging_ = false, haveHl_ = false;
    bool pointerIn_ = false;
    double cx_ = -1, cy_ = -1, ax_ = 0, ay_ = 0;
    int hover_ = -1;
    Rect shot_;          // area being flashed after a capture
    std::string toast_;  // e.g. "Copied #A1B2C3"
    double toastAt_ = 0;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0); // for callbacks that outlive us
};
