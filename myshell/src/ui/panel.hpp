#pragma once
#include <map>
#include <string>
#include <vector>

#include "../services/extra.hpp"
#include "../wl/app.hpp"
#include "kit.hpp"

class Panel : public LayerSurface {
public:
    explicit Panel(Output* o);
    ~Panel() override;
    enum class Sheet { None, More, Wifi, Bluetooth };
    void open(Sheet sheet = Sheet::None);
    void close();
    void toggle() { (visible() && !closing_) ? close() : open(); }

    void paint(Painter& p) override;
    void pointerMotion(double x, double y) override;
    void pointerLeave() override;
    void pointerButton(uint32_t button, bool pressed) override;
    void key(xkb_keysym_t sym, const std::string& utf8, uint32_t mods) override;

private:
    struct Toggle {
        const char* name;
        const char* iconOn;
        const char* iconOff;
        kit::ShapeDef shape;
        std::function<bool()> get;
        std::function<void(bool)> set;
        kit::Anim anim;
    };
    void paintSearch(Painter& p, float y0, float y1);
    void paintClipboard(Painter& p, float y0, float y1);
    void paintHome(Painter& p, float y0, float y1);
    void paintFooter(Painter& p, float fy, float cy);
    void paintTodo(Painter& p, float x, float y, float w, float bottom);
    void paintSheet(Painter& p);
    void paintMore(Painter& p, float x, float y, float w);
    void paintWifi(Painter& p, float x, float y, float w);
    void paintBluetooth(Painter& p, float x, float y, float w);
    float sheetHeight() const;
    void drawSwitch(Painter& p, int id, float x, float y, bool on, std::function<void()> fn);
    void setSheet(Sheet s);
    void drawToggle(Painter& p, Toggle& t, int id, float x, float y, float size);
    const Texture& art(const std::string& url);
    void launchSelected();

    kit::Hits hits_;
    kit::Anim fade_, sheet_;
    bool closing_ = false, sheetOpen_ = false;
    Sheet sheetKind_ = Sheet::None;
    std::string pwSsid_, password_; // Wi-Fi network being typed into
    int scanTimer_ = 0, spinTimer_ = 0;
    std::string query_;
    bool todoEditing_ = false;
    std::string todoText_;
    int selected_ = 0;
    std::vector<const apps::App*> results_;
    std::vector<std::string> clipAll_, clip_; // cliphist lines ("id<TAB>preview"), all and shown
    bool clipLoaded_ = false, clipLoading_ = false;
    std::vector<Toggle> dock_, more_;
    std::map<std::string, Texture> art_;
    std::map<std::string, bool> artPending_;
    float zoomAmp_ = 0.14f;
    float fade_v_ = 1; // current fade, used by col()
    Color col(Color c) const { return c.alpha(fade_v_); }
};
