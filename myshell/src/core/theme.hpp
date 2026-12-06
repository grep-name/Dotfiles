#pragma once
#include <string>
#include <vector>

#include "color.hpp"

// Material 3 dark scheme generated from the wallpaper by matugen.
struct Theme {
    Color background, surface, surfaceContainerLowest, surfaceContainerLow, surfaceContainer,
        surfaceContainerHigh, surfaceContainerHighest, onSurface, onSurfaceVariant, outline, outlineVariant,
        primary, onPrimary, primaryContainer, onPrimaryContainer, secondary, secondaryContainer,
        onSecondaryContainer, tertiary, onTertiary, tertiaryContainer, onTertiaryContainer, error;

    static Theme& get();
    // Loads colours for the wallpaper, generating and caching them if needed.
    void load(const std::string& wallpaper);
    // Where matugen's output for this wallpaper is cached.
    static std::string cachePath(const std::string& wallpaper);
    static std::vector<std::string> matugenArgs(const std::string& wallpaper);
};

struct Config {
    std::string wallpaper;
    static Config& get();
    void load();
    void save() const; // writes the wallpaper back, keeping other lines
};

std::string homePath(const std::string& rel);
