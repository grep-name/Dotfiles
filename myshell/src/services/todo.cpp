#include "todo.hpp"

#include <filesystem>
#include <fstream>

#include "../core/theme.hpp"

namespace todo {
namespace {
std::vector<Item> gItems;
bool gLoaded = false;

std::string file() { return homePath(".local/share/myshell/todo.txt"); }

void load() {
    gLoaded = true;
    std::ifstream in(file());
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 4 || line[0] != '[' || line[2] != ']') continue;
        gItems.push_back({line.substr(4), line[1] == 'x'});
    }
}

void save() {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(file()).parent_path(), ec);
    const std::string tmp = file() + ".tmp";
    {
        std::ofstream out(tmp);
        for (const auto& it : gItems) out << (it.done ? "[x] " : "[ ] ") << it.text << '\n';
    }
    std::filesystem::rename(tmp, file(), ec);
}
} // namespace

const std::vector<Item>& items() {
    if (!gLoaded) load();
    return gItems;
}
void add(const std::string& text) {
    items();
    std::string t = text;
    while (!t.empty() && t.back() == ' ') t.pop_back();
    while (!t.empty() && t.front() == ' ') t.erase(0, 1);
    if (t.empty()) return;
    gItems.push_back({t, false});
    save();
}
void toggle(size_t i) {
    if (i >= items().size()) return;
    gItems[i].done = !gItems[i].done;
    save();
}
void remove(size_t i) {
    if (i >= items().size()) return;
    gItems.erase(gItems.begin() + long(i));
    save();
}
} // namespace todo
