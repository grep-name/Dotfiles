#include "icons.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

#include "../core/theme.hpp"
#include "extra.hpp"

namespace fs = std::filesystem;

namespace icons {
namespace {

std::map<std::string, std::string> gIndex; // icon name -> best file
bool gIndexed = false;
std::map<std::string, Texture> gCache;

std::string readKey(const std::string& file, const std::string& section, const std::string& key) {
    std::ifstream in(file);
    bool inSection = false;
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with('[')) { inSection = line == "[" + section + "]"; continue; }
        if (inSection && line.starts_with(key + "=")) return line.substr(key.size() + 1);
    }
    return {};
}

std::vector<std::string> iconDirs() {
    std::vector<std::string> d = {homePath(".local/share/icons"), homePath(".icons")};
    const char* xdg = std::getenv("XDG_DATA_DIRS");
    std::stringstream ss(xdg && *xdg ? xdg : "/usr/local/share:/usr/share");
    for (std::string s; std::getline(ss, s, ':');)
        if (!s.empty()) d.push_back(s + "/icons");
    return d;
}

// Ranks a file: scalable beats big PNGs beats small ones.
int rank(const fs::path& p) {
    if (p.extension() == ".svg") return 1000;
    for (auto& part : p)
        if (int n = std::atoi(part.string().c_str()); n > 0) return n;
    return 1;
}

void indexTheme(const std::string& theme, std::vector<std::string>& seen) {
    if (theme.empty() || std::find(seen.begin(), seen.end(), theme) != seen.end()) return;
    seen.push_back(theme);
    std::string inherits;
    std::map<std::string, std::pair<int, std::string>> found;
    for (const auto& base : iconDirs()) {
        const fs::path dir = fs::path(base) / theme;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        if (inherits.empty()) inherits = readKey((dir / "index.theme").string(), "Icon Theme", "Inherits");
        for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::follow_directory_symlink, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const auto& p = it->path();
            const auto ext = p.extension();
            if (ext != ".svg" && ext != ".png") continue;
            if (p.string().find("/apps") == std::string::npos) continue;
            const std::string name = p.stem().string();
            const int r = rank(p);
            auto& f = found[name];
            if (r > f.first) f = {r, p.string()};
        }
    }
    for (auto& [name, f] : found) gIndex.try_emplace(name, f.second); // earlier themes win
    std::stringstream ss(inherits);
    for (std::string t; std::getline(ss, t, ',');) indexTheme(t, seen);
}

void buildIndex() {
    gIndexed = true;
    std::string theme = readKey(homePath(".config/kdeglobals"), "Icons", "Theme");
    std::vector<std::string> seen;
    indexTheme(theme, seen);
    indexTheme("breeze", seen);
    indexTheme("Adwaita", seen);
    indexTheme("hicolor", seen);
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/usr/share/pixmaps", ec)) {
        const auto ext = e.path().extension();
        if (ext == ".svg" || ext == ".png") gIndex.try_emplace(e.path().stem().string(), e.path().string());
    }
}

} // namespace

const Texture& get(const std::string& name, int px) {
    static const Texture none;
    if (name.empty()) return none;
    const std::string key = name + "@" + std::to_string(px);
    if (auto it = gCache.find(key); it != gCache.end()) return it->second;
    std::string path;
    if (name.starts_with('/')) path = name;
    else {
        if (!gIndexed) buildIndex();
        if (auto it = gIndex.find(name); it != gIndex.end()) path = it->second;
    }
    return gCache[key] = path.empty() ? Texture{} : loadImage(path, px);
}

const Texture& forClass(const std::string& cls, int px) {
    const Texture& t = get(apps::iconForClass(cls), px);
    if (t) return t;
    return get("application-x-executable", px);
}

} // namespace icons
