#pragma once
#include "../wl/app.hpp"
#include "kit.hpp"

// A centred card over a dimmed, blurred screen, used by the cheat sheet and the
// wallpaper picker. It zooms in like the Super panel and closes on Esc, on a
// right click, or on a click outside the card.
class Modal : public LayerSurface {
public:
    Modal(Output* o, const char* ns);
    void open();
    void close();
    void toggle() { (visible() && !closing_) ? close() : open(); }
    bool closing() const { return closing_; }

    void paint(Painter& p) final;
    void pointerMotion(double x, double y) override;
    void pointerLeave() override;
    void pointerButton(uint32_t button, bool pressed) override;
    void key(xkb_keysym_t sym, const std::string& utf8, uint32_t mods) override;

protected:
    // Card size for a w x h screen.
    virtual void cardSize(float w, float h, float& cw, float& ch) = 0;
    virtual void paintCard(Painter& p, float x, float y, float w, float h) = 0;
    virtual void onOpen() {}
    // Return true if the key was used.
    virtual bool onKey(xkb_keysym_t, const std::string&, uint32_t) { return false; }
    // Asks for another frame while something inside the card is animating.
    void keepAnimating() { busy_ = true; }

    kit::Hits hits_;
    float fade_v_ = 1;
    Color col(Color c) const { return c.alpha(fade_v_); }

private:
    kit::Anim fade_;
    bool closing_ = false, busy_ = false;
    float zoomAmp_ = 0.08f;
    float cx_ = 0, cy_ = 0, cw_ = 0, ch_ = 0;
};
