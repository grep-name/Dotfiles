#pragma once
#include <string>

#include "../wl/app.hpp"
#include "kit.hpp"

// end4-style value indicator under the bar for volume and brightness.
class Osd : public LayerSurface {
public:
    explicit Osd(Output* o);
    void showValue(const std::string& icon, const std::string& name, float value);
    void paint(Painter& p) override;

private:
    std::string icon_, name_;
    kit::Anim value_, appear_;
    int timer_ = 0;
    bool leaving_ = false;
};
