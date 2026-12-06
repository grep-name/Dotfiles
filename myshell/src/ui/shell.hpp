#pragma once
#include <string>
#include <vector>
// Hooks the UI pieces use to reach each other; implemented in main.cpp.
namespace shell {
void togglePanel();
void openPanelSheet(int sheet); // 2 = Wi-Fi, 3 = Bluetooth
void redrawAll();
std::vector<std::string> wallpaperList(); // images in ~/Pictures, sorted
void setWallpaper(std::string path);     // path, "next" or "prev"
}
