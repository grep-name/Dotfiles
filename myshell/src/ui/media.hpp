#pragma once
#include <functional>
#include <map>
#include <string>

#include "../wl/app.hpp"
#include "kit.hpp"

// end4-style media card under the bar: tinted by the album art, with the
// art blurred behind it. Opens while the bar's media item is hovered.
class MediaPopout : public LayerSurface {
public:
    static constexpr int kW = 440, kH = 160, kMargin = 10; // surface size; the card sits kMargin inside
    MediaPopout(Output* o, int left);
    ~MediaPopout() override;
    void open();
    void close();
    bool isOpen() const { return visible() && !closing_; }
    std::function<void(bool inside)> onHover; // pointer entered / left the card

    void paint(Painter& p) override;
    void pointerMotion(double x, double y) override;
    void pointerLeave() override;
    void pointerButton(uint32_t button, bool pressed) override;

private:
    struct Art { Texture tex, blur; Color avg{0, 0, 0, 0}; };
    const Art* art(const std::string& url);
    void loadArt(const std::string& url, const std::string& file);
    kit::Anim appear_;
    kit::Hits hits_;
    bool closing_ = false, inside_ = false;
    int timer_ = 0, waveTimer_ = 0;
    std::map<std::string, Art> art_;
    std::map<std::string, bool> pending_;
};
