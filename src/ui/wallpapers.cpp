#include "wallpapers.hpp"

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "../core/loop.hpp"
#include "../services/sys.hpp"
#include "shell.hpp"

namespace {
constexpr float kPad = 40, kGap = 20, kHeader = 52 + 32, kName = 30;
constexpr int kThumb = 100, kBrowse = 1;
}

struct WallpaperPicker::Shared {
    std::mutex m;
    std::vector<std::pair<std::string, Image>> done;
    bool stop = false;
    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    ~Shared() { ::close(efd); }
};

WallpaperPicker::WallpaperPicker(Output* o) : Modal(o, "myshell-panel"), shared_(std::make_shared<Shared>()) {
    Loop::get().addFd(shared_->efd, POLLIN, [this](short) {
        uint64_t n;
        (void)!read(shared_->efd, &n, sizeof n);
        std::vector<std::pair<std::string, Image>> done;
        {
            std::lock_guard lk(shared_->m);
            done.swap(shared_->done);
        }
        for (auto& [path, img] : done) {
            if (auto it = thumbs_.find(path); it != thumbs_.end()) freeTexture(it->second);
            thumbs_[path] = uploadImage(img);
        }
        if (visible()) redraw();
    });
}

WallpaperPicker::~WallpaperPicker() {
    {
        std::lock_guard lk(shared_->m);
        shared_->stop = true;
    }
    Loop::get().removeFd(shared_->efd);
    for (auto& [k, t] : thumbs_) freeTexture(t);
}

void WallpaperPicker::onOpen() {
    files_ = shell::wallpaperList();
    const auto it = std::find(files_.begin(), files_.end(), Config::get().wallpaper);
    sel_ = it == files_.end() ? 0 : int(it - files_.begin());
    scroll_ = 0;
    // Decode thumbnails we don't have yet, one after another, off the main loop.
    std::vector<std::string> todo;
    for (const auto& f : files_)
        if (!queued_[f]) queued_[f] = true, todo.push_back(f);
    if (todo.empty()) return;
    std::thread([s = shared_, todo] {
        for (const auto& f : todo) {
            {
                std::lock_guard lk(s->m);
                if (s->stop) return;
            }
            Image img = decodeImage(f, 720);
            std::lock_guard lk(s->m);
            s->done.emplace_back(f, std::move(img));
            const uint64_t one = 1;
            (void)!write(s->efd, &one, sizeof one);
        }
    }).detach();
}

void WallpaperPicker::apply(size_t i) {
    if (i >= files_.size()) return;
    shell::setWallpaper(files_[i]);
    close();
}

void WallpaperPicker::browse() {
    // The dialog is a normal window, which would sit under this overlay.
    close();
    sys::run({"zenity", "--file-selection", "--title=Choose a wallpaper", "--filename=" + homePath("Pictures") + "/",
              "--file-filter=Images | *.jpg *.jpeg *.png *.JPG *.JPEG *.PNG"},
             [](std::string out) {
                 while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
                 if (!out.empty()) shell::setWallpaper(out);
             });
}

void WallpaperPicker::cardSize(float w, float h, float& cw, float& ch) {
    cw = std::min(1320.f, w - 160);
    cols_ = cw > 1000 ? 3 : 2;
    const float tw = (cw - 2 * kPad - (cols_ - 1) * kGap) / cols_;
    const float th = tw * h / w; // thumbnails share the screen's shape
    rowStep_ = th + kName + kGap;
    const int rows = std::max(1, int((files_.size() + size_t(cols_) - 1) / size_t(cols_)));
    const float content = rows * rowStep_ - kGap;
    ch = std::min(h - 120, kPad + kHeader + content + kPad);
    viewH_ = ch - kPad - kHeader - kPad / 2;
    maxScroll_ = std::max(0.f, content - viewH_);
    scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
}

void WallpaperPicker::paintCard(Painter& p, float x, float y, float w, float) {
    const auto& th = Theme::get();
    const float bs = 52;
    kit::shape(p, x + kPad, y + kPad, bs, kit::kFlower, col(th.tertiaryContainer));
    text::icon(p, "wallpaper", x + kPad + bs / 2, y + kPad + bs / 2, 26, col(th.onTertiaryContainer), 1, 500);
    const TextStyle title{Font::Sans, 30, 700, col(th.onSurface)};
    const TextStyle sub{Font::Sans, 14, 500, col(th.onSurfaceVariant)};
    text::draw(p, "Wallpapers", x + kPad + bs + 18, y + kPad - 2, title);
    text::draw(p, "~/Pictures · " + std::to_string(files_.size()) + (files_.size() == 1 ? " image" : " images"),
               x + kPad + bs + 18, y + kPad + 32, sub);

    // "Browse" tonal button
    {
        const TextStyle bt{Font::Sans, 15, 700, col(th.onSecondaryContainer)};
        const std::string label = "Browse";
        const float bw = 20 + 22 + 8 + text::width(label, bt) + 22, bh = 44;
        const float bx = x + w - kPad - bw, by = y + kPad + (bs - bh) / 2;
        Color bg = th.secondaryContainer;
        if (hits_.hovered == kBrowse) bg = bg.mix(th.onSecondaryContainer, 0.08f);
        p.rect(bx, by, bw, bh, bh / 2, col(bg));
        text::icon(p, "folder_open", bx + 20 + 11, by + bh / 2, 22, col(th.onSecondaryContainer), 0, 500);
        text::drawBaseline(p, label, bx + 20 + 22 + 8, by + bh / 2 + text::capHeight(bt) / 2, bt);
        hits_.add(kBrowse, bx, by, bw, bh, [this] { browse(); });
    }

    const float top = y + kPad + kHeader;
    if (files_.empty()) {
        text::draw(p, "No images in ~/Pictures yet. Use Browse to pick one from anywhere.", x + kPad, top + 10, sub);
        return;
    }
    const float tw = (w - 2 * kPad - (cols_ - 1) * kGap) / cols_;
    const float tH = rowStep_ - kName - kGap;
    const TextStyle name{Font::Sans, 13, 500, col(th.onSurfaceVariant)};
    const TextStyle nameOn{Font::Sans, 13, 700, col(th.primary)};
    p.clip(x, top - 8, w, viewH_ + 8);
    for (size_t i = 0; i < files_.size(); ++i) {
        const float tx = x + kPad + (i % size_t(cols_)) * (tw + kGap);
        const float ty = top + (i / size_t(cols_)) * rowStep_ - scroll_;
        if (ty + rowStep_ < top - 8 || ty > top + viewH_) continue;
        const bool current = files_[i] == Config::get().wallpaper;
        const bool sel = int(i) == sel_, hover = hits_.hovered == kThumb + int(i);
        if (sel) p.border(tx - 6, ty - 6, tw + 12, tH + 12, 26, 3, col(th.primary));
        if (auto it = thumbs_.find(files_[i]); it != thumbs_.end() && it->second)
            p.image(it->second, tx, ty, tw, tH, 20, fade_v_, true);
        else
            p.rect(tx, ty, tw, tH, 20, col(th.surfaceContainerHigh));
        if (hover && !sel) p.rect(tx, ty, tw, tH, 20, Color{1, 1, 1, 0.08f * fade_v_});
        if (current) {
            const float s = 40;
            kit::shape(p, tx + tw - s - 10, ty + 10, s, kit::kSun, col(th.primary));
            text::icon(p, "check", tx + tw - s / 2 - 10, ty + 10 + s / 2, 22, col(th.onPrimary), 1, 700);
        }
        std::string fn = std::filesystem::path(files_[i]).stem().string();
        std::replace(fn.begin(), fn.end(), '-', ' ');
        const auto& ns = current ? nameOn : name;
        text::draw(p, text::elide(fn, ns, tw - 8), tx + 4, ty + tH + 8, ns);
        hits_.add(kThumb + int(i), tx, std::max(ty, top - 8), tw, tH, [this, i] { apply(i); });
    }
    p.unclip();
    if (maxScroll_ > 0) { // thin scroll indicator
        const float trackH = viewH_, thumbH = std::max(40.f, trackH * viewH_ / (viewH_ + maxScroll_));
        const float sy = top + (trackH - thumbH) * scroll_ / maxScroll_;
        p.rect(x + w - 14, sy, 4, thumbH, 2, col(th.onSurfaceVariant.alpha(0.5f)));
    }
}

void WallpaperPicker::scroll(double dy) {
    scroll_ = std::clamp(scroll_ + float(dy) * 4, 0.f, maxScroll_);
    redraw();
}

void WallpaperPicker::ensureVisible() {
    const float rowTop = (sel_ / cols_) * rowStep_;
    if (rowTop < scroll_) scroll_ = rowTop;
    if (rowTop + rowStep_ > scroll_ + viewH_) scroll_ = rowTop + rowStep_ - viewH_;
    scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
}

bool WallpaperPicker::onKey(xkb_keysym_t sym, const std::string&, uint32_t) {
    const int n = int(files_.size());
    switch (sym) {
    case XKB_KEY_Left: sel_ = std::max(0, sel_ - 1); break;
    case XKB_KEY_Right: sel_ = std::min(n - 1, sel_ + 1); break;
    case XKB_KEY_Up: if (sel_ - cols_ >= 0) sel_ -= cols_; break;
    case XKB_KEY_Down: if (sel_ + cols_ < n) sel_ += cols_; break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: apply(size_t(sel_)); return true;
    case XKB_KEY_o: browse(); return true;
    default: return false;
    }
    ensureVisible();
    return true;
}
