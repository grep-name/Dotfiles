#include "theme.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

std::string homePath(const std::string& rel) {
    const char* home = std::getenv("HOME");
    return std::string(home ? home : "") + "/" + rel;
}

Config& Config::get() {
    static Config c;
    return c;
}

void Config::load() {
    const std::string path = homePath(".config/myshell/config");
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        const auto eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        std::string key = line.substr(0, eq), val = line.substr(eq + 1);
        while (!val.empty() && val.front() == ' ') val.erase(0, 1);
        if (!key.empty() && key.back() == ' ') key.pop_back();
        if (val.starts_with("~/")) val = homePath(val.substr(2));
        if (key == "wallpaper") wallpaper = val;
    }
}

Theme& Theme::get() {
    static Theme t = [] {
        Theme d; // baseline purple fallback
        auto h = Color::hex;
        d.background = h("#141218"), d.surface = h("#141218"), d.surfaceContainerLowest = h("#0F0D13"),
        d.surfaceContainerLow = h("#1D1B20"), d.surfaceContainer = h("#211F26"), d.surfaceContainerHigh = h("#2B2930"),
        d.surfaceContainerHighest = h("#36343B"), d.onSurface = h("#E6E0E9"), d.onSurfaceVariant = h("#CAC4D0"),
        d.outline = h("#938F99"), d.outlineVariant = h("#49454F"), d.primary = h("#D0BCFF"), d.onPrimary = h("#381E72"),
        d.primaryContainer = h("#4F378B"), d.onPrimaryContainer = h("#EADDFF"), d.secondary = h("#CCC2DC"),
        d.secondaryContainer = h("#4A4458"), d.onSecondaryContainer = h("#E8DEF8"), d.tertiary = h("#EFB8C8"),
        d.onTertiary = h("#492532"), d.tertiaryContainer = h("#633B48"), d.onTertiaryContainer = h("#FFD8E4"), d.error = h("#FFB4AB");
        return d;
    }();
    return t;
}

namespace {

// Finds  "name": { ... "dark": { "color": "#rrggbb" } ... }  in matugen's JSON.
bool pick(const std::string& json, const std::string& name, Color& out) {
    const auto key = json.find("\"" + name + "\"");
    if (key == std::string::npos) return false;
    const auto dark = json.find("\"dark\"", key);
    const auto hash = json.find('#', dark);
    if (dark == std::string::npos || hash == std::string::npos || hash - key > 200) return false;
    out = Color::hex(std::string_view(json).substr(hash, 7));
    return true;
}

std::string run(const std::string& wallpaper) {
    int pipefd[2];
    if (pipe(pipefd)) return {};
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(pipefd[1], 1);
        close(pipefd[0]);
        close(pipefd[1]);
        execlp("matugen", "matugen", "image", wallpaper.c_str(), "-m", "dark", "--json", "hex", "--dry-run",
               "--prefer", "saturation", "-q", static_cast<char*>(nullptr));
        _exit(127);
    }
    close(pipefd[1]);
    std::string out;
    char buf[4096];
    for (ssize_t n; (n = read(pipefd[0], buf, sizeof buf)) > 0;) out.append(buf, static_cast<size_t>(n));
    close(pipefd[0]);
    int status;
    waitpid(pid, &status, 0);
    return out;
}

} // namespace

std::string Theme::cachePath(const std::string& wallpaper) {
    struct stat st{};
    stat(wallpaper.c_str(), &st);
    const std::string dir = homePath(".cache/myshell");
    fs::create_directories(dir);
    return dir + "/colors-" + std::to_string(std::hash<std::string>{}(wallpaper)) + "-" + std::to_string(st.st_mtime) +
           ".json";
}

std::vector<std::string> Theme::matugenArgs(const std::string& wallpaper) {
    return {"matugen", "image", wallpaper, "-m", "dark", "--json", "hex", "--dry-run", "--prefer", "saturation", "-q"};
}

void Config::save() const {
    const std::string path = homePath(".config/myshell/config");
    std::vector<std::string> lines;
    bool found = false;
    {
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);) {
            std::string key = line.substr(0, line.find('='));
            while (!key.empty() && key.back() == ' ') key.pop_back();
            if (key == "wallpaper") line = "wallpaper = " + wallpaper, found = true;
            lines.push_back(line);
        }
    }
    if (!found) lines.push_back("wallpaper = " + wallpaper);
    std::ofstream out(path);
    for (auto& l : lines) out << l << "\n";
}

void Theme::load(const std::string& wallpaper) {
    if (wallpaper.empty()) return;
    struct stat st{};
    if (stat(wallpaper.c_str(), &st)) return;
    const std::string cache = cachePath(wallpaper);
    std::string json;
    if (std::ifstream in(cache); in) {
        std::stringstream ss;
        ss << in.rdbuf();
        json = ss.str();
    } else {
        json = run(wallpaper);
        if (json.find("\"colors\"") != std::string::npos) std::ofstream(cache) << json;
    }
    const auto colors = json.find("\"colors\"");
    if (colors == std::string::npos) return;
    const std::string c = json.substr(colors);
    pick(c, "background", background);
    pick(c, "surface", surface);
    pick(c, "surface_container_lowest", surfaceContainerLowest);
    pick(c, "surface_container_low", surfaceContainerLow);
    pick(c, "surface_container", surfaceContainer);
    pick(c, "surface_container_high", surfaceContainerHigh);
    pick(c, "surface_container_highest", surfaceContainerHighest);
    pick(c, "on_surface", onSurface);
    pick(c, "on_surface_variant", onSurfaceVariant);
    pick(c, "outline", outline);
    pick(c, "outline_variant", outlineVariant);
    pick(c, "primary", primary);
    pick(c, "on_primary", onPrimary);
    pick(c, "primary_container", primaryContainer);
    pick(c, "on_primary_container", onPrimaryContainer);
    pick(c, "secondary", secondary);
    pick(c, "secondary_container", secondaryContainer);
    pick(c, "on_secondary_container", onSecondaryContainer);
    pick(c, "tertiary", tertiary);
    pick(c, "on_tertiary", onTertiary);
    pick(c, "tertiary_container", tertiaryContainer);
    pick(c, "on_tertiary_container", onTertiaryContainer);
    pick(c, "error", error);
}
