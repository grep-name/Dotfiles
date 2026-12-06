#pragma once
#include "../wl/app.hpp"
#include "kit.hpp"
#include "media.hpp"
#include <memory>

struct zwp_idle_inhibitor_v1;

class Bar : public LayerSurface {
public:
    explicit Bar(Output* o);
    ~Bar() override;
    void paint(Painter& p) override;
    void pointerMotion(double x, double y) override;
    void pointerLeave() override;
    void pointerButton(uint32_t button, bool pressed) override;
    void scroll(double dy) override;
    void setInhibit(bool on);
    void toggleMedia() { toggleMedia(mediaCenter_); }

    static constexpr int kHeight = 40;
    static constexpr int kCorner = 23;

private:
    kit::Hits hits_;
    kit::Anim wsX_;
    bool wsInit_ = false;
    double mx_ = 0;
    float mediaCenter_ = 0;
    zwp_idle_inhibitor_v1* inhibitor_ = nullptr;
    std::unique_ptr<MediaPopout> media_;
    Output* out_;
    void toggleMedia(float centerX);
    void hoverMedia(bool inBar, bool inPopout);
    bool overMedia_ = false, overPopout_ = false;
    int mediaTimer_ = 0;
};

// Black rounded corners at the bottom of the screen.
class Corner : public LayerSurface {
public:
    Corner(Output* o, bool right);
    void paint(Painter& p) override;
private:
    bool right_;
};

class Wallpaper : public LayerSurface {
public:
    explicit Wallpaper(Output* o);
    void paint(Painter& p) override;
    void reload(); // crossfades to the configured wallpaper
private:
    Texture tex_, old_;
    kit::Anim fade_;
    Output* out_;
};
