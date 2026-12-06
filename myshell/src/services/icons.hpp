#pragma once
#include <string>

#include "../core/gfx.hpp"

// Freedesktop icon theme lookup (the theme KDE or GNOME is set to, then
// hicolor and pixmaps). Icons are rasterized once and cached as textures.
namespace icons {
const Texture& get(const std::string& name, int px); // empty texture if not found
const Texture& forClass(const std::string& windowClass, int px);
}
