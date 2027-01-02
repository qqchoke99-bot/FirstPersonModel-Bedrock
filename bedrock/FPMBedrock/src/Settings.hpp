// Single source of truth: Mod Menu, the dex screen and the hooks all read this.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <type_traits>

namespace fpm {
enum Hands { kHandsOff, kHandsAll, kHandsDouble, kHandsItems };

struct Settings {
    bool enabled = true, enabledByDefault = true, dynamicMode = true, noDither = true;
    bool naturalArms = true, readHeld = true, skipSwimming = false;
    int camSneakY = 0, camSwimY = 0, camSitY = 0, camSleepY = 0;
    bool hideJacket = false, hideSleeves = false, hidePants = false;
    int xOffset = 9, sneakXOffset = -5, sitXOffset = 0; // 34 / 22 cm, as FirstPersonBody // cm, -40..40, as in Java FPM
    int camOffX = 0, camOffY = 0;                      // cm, 0 = vanilla camera
    int handsMode = kHandsOff;
    std::string normalItems; // per-item "normal" that overrides an addon rule
    int modelSize = 100;
    std::string seenItems; // items held so far, offered in the item menu
    std::string autoVanillaHands, disableItems = "exposure:camera";

    template <class F> void visit(F&& f) {
        f("enabled", enabled); f("enabledByDefault", enabledByDefault); f("dynamicMode", dynamicMode);
        f("noDither", noDither); f("naturalArms", naturalArms); f("itemRead", readHeld); f("skipSwimming", skipSwimming);
        f("camSneakY", camSneakY, -150, 150); f("camSwimY", camSwimY, -150, 150);
        f("camSitY", camSitY, -150, 150); f("camSleepY", camSleepY, -150, 150); f("hideJacket", hideJacket); f("hideSleeves", hideSleeves);
        f("hidePants", hidePants);
        f("xOffset", xOffset, -40, 40); f("sneakXOffset", sneakXOffset, -40, 40);
        f("sitXOffset", sitXOffset, -40, 40); f("camOffX", camOffX, -100, 100);
        f("camOffY", camOffY, -100, 100); f("handsMode", handsMode, 0, 3);
        f("autoVanillaHands", autoVanillaHands); f("disableItems", disableItems);
        f("seenItems", seenItems); f("normalItems", normalItems); f("modelSize", modelSize, 50, 120);
    }
    bool set(std::string_view key, std::string_view value) {
        const std::string v(value);
        bool found = false;
        visit([&](const char* k, auto& field, auto... range) {
            if (key != k) return;
            if constexpr (sizeof...(range) == 2) {
                char* end = nullptr;
                float n = std::strtof(v.c_str(), &end); // menu may send "12.00"
                if (end == v.c_str() || n != n) return;
                const int lim[] = {range...};
                n = n < lim[0] ? lim[0] : n > lim[1] ? lim[1] : n;
                field = static_cast<int>(n < 0 ? n - 0.5f : n + 0.5f);
            } else if constexpr (requires { field.clear(); }) {
                field = v;
            } else {
                field = v == "true" || v == "1";
            }
            found = true;
        });
        return found;
    }
    std::string dump() {
        std::string out;
        visit([&](const char* k, auto& field, auto...) {
            out += k; out += '=';
            if constexpr (requires { field.clear(); }) out += field;
            else if constexpr (std::is_same_v<decltype(field), bool&>) out += field ? "true" : "false";
            else out += std::to_string(field);
            out += '\n';
        });
        return out;
    }
    void load(const std::string& path) {
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);) {
            const auto eq = line.find('=');
            if (eq != std::string::npos) set(line.substr(0, eq), line.substr(eq + 1));
        }
        enabled = enabledByDefault;
    }
    bool save(const std::string& path) {
        std::ofstream out(path, std::ios::trunc);
        out << dump();
        return out.good();
    }
};

// "ns:name" matches exactly; a bare "name" matches any namespace.
inline bool listHas(std::string_view list, std::string_view item) {
    if (item.empty()) return false;
    const auto colon = item.find(':');
    const auto bare = colon == std::string_view::npos ? item : item.substr(colon + 1);
    while (!list.empty()) {
        const auto cut = list.find_first_of(", ");
        const auto tok = list.substr(0, cut);
        if (!tok.empty() && (tok == item || tok == bare)) return true;
        if (cut == std::string_view::npos) break;
        list.remove_prefix(cut + 1);
    }
    return false;
}

// Item rule first, then the addon rule "namespace:*". 0 normal, 1 vanilla hands, 2 disable.
template <class S>
int itemState(const S& c, std::string_view name) {
    if (listHas(c.normalItems, name)) return 0;
    if (listHas(c.disableItems, name)) return 2;
    if (listHas(c.autoVanillaHands, name)) return 1;
    const auto colon = name.find(':');
    const std::string all = std::string(colon == std::string_view::npos ? "minecraft" : name.substr(0, colon)) + ":*";
    return listHas(c.disableItems, all) ? 2 : listHas(c.autoVanillaHands, all) ? 1 : 0;
}

// Game HashedString = { u64 hash; libc++ (NDK) std::string name; }.
// `read(src, dst, n)` must fail instead of faulting on a bad pointer.
template <class Read>
std::string hashedStringName(const void* hs, Read&& read) {
    unsigned char raw[24];
    if (!hs || !read(static_cast<const char*>(hs) + 8, raw, sizeof raw)) return {};
    char buf[128];
    if (!(raw[0] & 1)) {
        const unsigned n = raw[0] >> 1;
        return n <= 22 ? std::string(reinterpret_cast<char*>(raw) + 1, n) : std::string();
    }
    std::uint64_t n; const char* data;
    std::memcpy(&n, raw + 8, 8); std::memcpy(&data, raw + 16, 8);
    if (n == 0 || n >= sizeof buf || !read(data, buf, n)) return {};
    return std::string(buf, n);
}
}
