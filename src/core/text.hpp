#pragma once
#include <string>
#include <string_view>

#include "color.hpp"

class Painter;

enum class Font { Sans, Rounded, Icons };

struct TextStyle {
    Font font = Font::Sans;
    float size = 15;
    float weight = 400;
    Color color{1, 1, 1, 1};
    float tracking = 0;   // extra px between letters
    float fill = 0;       // Material Symbols FILL axis (0 outline, 1 filled)
    float round = 0;      // Google Sans Flex ROND axis (0..100)
};

namespace text {
bool init();
// Width of a single line in logical px.
float width(std::string_view s, const TextStyle& st);
// Draws a line whose top (ascent line) is at y. Returns the advance width.
float draw(Painter& p, std::string_view s, float x, float y, const TextStyle& st);
// Draws a line whose baseline is at y.
float drawBaseline(Painter& p, std::string_view s, float x, float y, const TextStyle& st);
// Ascent of the font at this size (distance from top to baseline).
float ascent(const TextStyle& st);
// Height of capital letters / digits, for optical centring.
float capHeight(const TextStyle& st);
// Shortens s with an ellipsis so it fits maxWidth.
std::string elide(std::string_view s, const TextStyle& st, float maxWidth);
// Material Symbols icon by ligature name, centred on (cx, cy).
void icon(Painter& p, std::string_view name, float cx, float cy, float size, Color c, float fill = 0,
          float weight = 400);
}
