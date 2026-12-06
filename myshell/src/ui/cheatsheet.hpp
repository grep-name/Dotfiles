#pragma once
#include <string>
#include <vector>

#include "modal.hpp"

// Super + / : every Hyprland bind that has a "Category: what it does"
// description, read live from `hyprctl binds`.
class Cheatsheet : public Modal {
public:
    explicit Cheatsheet(Output* o) : Modal(o, "myshell-panel") {}

protected:
    void cardSize(float w, float h, float& cw, float& ch) override;
    void paintCard(Painter& p, float x, float y, float w, float h) override;
    void onOpen() override;

private:
    struct Row {
        std::string what;
        std::vector<std::vector<std::string>> combos; // each: keycaps, e.g. {"Super", "Shift", "S"}
    };
    struct Group {
        std::string name;
        std::vector<Row> rows;
    };
    void parse(const std::string& out);
    float groupHeight(const Group& g) const;
    std::vector<Group> groups_;
    bool loaded_ = false;
};
