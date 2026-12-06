#pragma once
#include <string>
#include <vector>

// A tiny todo list kept in ~/.local/share/myshell/todo.txt, one task per
// line as "[ ] text" or "[x] text".
namespace todo {
struct Item {
    std::string text;
    bool done = false;
};
const std::vector<Item>& items();
void add(const std::string& text);
void toggle(size_t i);
void remove(size_t i);
}
