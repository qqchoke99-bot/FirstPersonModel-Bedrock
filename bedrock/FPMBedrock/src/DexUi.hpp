#pragma once
#include <string>
namespace fpm::ui {
struct Callbacks {
    std::string (*get)();
    std::string (*held)();
    void (*set)(const std::string& key, const std::string& value);
};
bool open(const Callbacks& callbacks); // false: Java side unavailable
}
