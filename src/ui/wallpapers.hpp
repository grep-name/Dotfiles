#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "modal.hpp"

// Super + W: a grid of the images in ~/Pictures. Click or Enter applies one;
// "Browse" opens a file dialog in ~/Pictures for anything else.
class WallpaperPicker : public Modal {
public:
    explicit WallpaperPicker(Output* o);
    ~WallpaperPicker() override;
    void scroll(double dy) override;

protected:
    void cardSize(float w, float h, float& cw, float& ch) override;
    void paintCard(Painter& p, float x, float y, float w, float h) override;
    void onOpen() override;
    bool onKey(xkb_keysym_t sym, const std::string& utf8, uint32_t mods) override;

private:
    struct Shared; // decode queue shared with the worker thread
    void apply(size_t i);
    void browse();
    void ensureVisible();
    std::shared_ptr<Shared> shared_;
    std::vector<std::string> files_;
    std::map<std::string, Texture> thumbs_;
    std::map<std::string, bool> queued_;
    int sel_ = 0, cols_ = 3;
    float scroll_ = 0, maxScroll_ = 0, rowStep_ = 1, viewH_ = 1;
};
