#pragma once
#include <cstdint>
#include <string_view>

struct Color {
    float r = 0, g = 0, b = 0, a = 1;
    static Color hex(std::string_view s) {
        if (!s.empty() && s[0] == '#') s.remove_prefix(1);
        auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return 0;
        };
        auto byte = [&](size_t i) { return i + 1 < s.size() ? (nib(s[i]) * 16 + nib(s[i + 1])) / 255.0f : 1.0f; };
        return {byte(0), byte(2), byte(4), s.size() >= 8 ? byte(6) : 1.0f};
    }
    Color alpha(float a2) const { return {r, g, b, a * a2}; }
    Color mix(Color o, float t) const {
        return {r + (o.r - r) * t, g + (o.g - g) * t, b + (o.b - b) * t, a + (o.a - a) * t};
    }
};
