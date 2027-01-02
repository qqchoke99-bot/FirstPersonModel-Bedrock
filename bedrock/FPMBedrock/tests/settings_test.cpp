#include "../src/Settings.hpp"
#include <cassert>
using namespace fpm;
int main() {
    assert(listHas("torch, ns:glock", "minecraft:torch"));
    assert(!listHas("ns:glock", "other:glock"));
    Settings a;
    assert(a.camOffX == 0 && a.camOffY == 0);
    a.set("xOffset", "99"); a.set("camOffY", "-12.00"); a.set("handsMode", "3");
    a.set("autoVanillaHands", "a, b"); a.set("hidePants", "true");
    assert(a.xOffset == 40 && a.camOffY == -12 && a.handsMode == 3 && a.hidePants);
    assert(a.save("/tmp/fpm.cfg"));
    Settings b; b.load("/tmp/fpm.cfg");
    assert(b.dump() == a.dump());
    auto read = [](const void* s, void* d, std::size_t n) { std::memcpy(d, s, n); return true; };
    struct { std::uint64_t hash; unsigned char str[24]; } hs{0x1234, {}};
    hs.str[0] = 5 << 1; std::memcpy(hs.str + 1, "torch", 5);
    assert(hashedStringName(&hs, read) == "torch");
    const char* longName = "minecraft:polished_blackstone_bricks";
    std::uint64_t n = std::strlen(longName);
    hs.str[0] = 1; std::memcpy(hs.str + 8, &n, 8); std::memcpy(hs.str + 16, &longName, 8);
    assert(hashedStringName(&hs, read) == longName);
    Settings r;
    r.set("disableItems", "ns:*"); r.set("normalItems", "ns:ok"); r.set("autoVanillaHands", "ns:hand");
    assert(itemState(r, "ns:gun") == 2 && itemState(r, "ns:ok") == 0);
    assert(itemState(r, "ns:hand") == 1 && itemState(r, "other:gun") == 0);
}
