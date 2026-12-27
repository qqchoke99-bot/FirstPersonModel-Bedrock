// Phase 1: local body visible in first person, head hidden.
// Signatures/layout: MC 26.62 arm64, re-located from BetterViewBobbing 2.4.0
// (TheRealBatu) and HeadHide (MIT).
#include <atomic>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <sys/uio.h>
#include <unistd.h>

#include "pl/Gloss.h"
#include "pl/Logger.hpp"
#include "pl/Mod.hpp"
#include "pl/memory/Hook.hpp"
#include "pl/memory/Signature.hpp"

#include "../third_party/HeadHide/include/headhide/BoneHide.hpp"
#include "../third_party/HeadHide/include/headhide/Identity.hpp"
#include "DexUi.hpp"
#include "Logic.hpp"
#include "ModMenuLink.hpp"
#include "Settings.hpp"

namespace {
constexpr const char* kGame = "libminecraftpe.so";

std::atomic<void*> gClient{nullptr};
std::atomic<int> gPerspective{0};      // 0 = first person
thread_local int tCrosshairDepth = 0;

int  (*oPerspective)(const void*);
bool (*oRenderModel)(void*);
bool (*oHandObjects)(void*, void*);
void (*oCrosshair)(void*, void*, void*, void*, int);
void* (*oBones)(void*, int, int);
bool (*gActorFlag)(void*, int);

std::mutex gLock;            // menu thread vs render thread
fpm::Settings gCfg;
std::string gCfgPath;

// Breadcrumb trail for crashes that leave no tombstone: fpm_log.txt in the mod folder.
// Each line is written with open/append/close, so it survives a sudden crash.
std::string gCrumbPath;
void crumb(const char* what) {
    if (gCrumbPath.empty()) return;
    if (std::FILE* f = std::fopen(gCrumbPath.c_str(), "a")) {
        std::fprintf(f, "%ld %s\n", static_cast<long>(std::time(nullptr)), what);
        std::fclose(f);
    }
}
void crumbOnce(std::atomic<bool>& done, const char* what) {
    if (!done.exchange(true)) crumb(what);
}
std::atomic<bool> gSeenPerspective{false}, gSeenRender{false}, gSeenCamera{false},
    gSeenHands{false}, gSeenBones{false}, gSeenArmHide{false}, gSeenBodyPush{false};
std::atomic<unsigned> gRenderFrames{0};
std::atomic<bool> gOff{false}, gVanillaHands{false}, gHideArms{false};
std::atomic<float> gPitch{0.0f}; // degrees, positive = looking down
std::string gHeld;               // guarded by gLock
std::atomic<int> gBoneDumps{0};   // debug dumps off for release
std::atomic<int> gCamDumps{0};
std::atomic<unsigned> gCamCalls{0};

void (*oSetupCamera)(void*, void*, float);
bool (*oDitherMobs)(void*);
float* (*gMatrixTop)(void*);
void (*gCameraDeps)(void*);
void* (*gItemName)(void*);   // returns a pointer whose first field is const char*

void* localPlayer(void* client) {
    if (!client) return nullptr;
    auto vt = *reinterpret_cast<void***>(client);
    return reinterpret_cast<void* (*)(void*)>(vt[0xF8 / 8])(client);
}

bool flag(void* actor, int id) { return gActorFlag(static_cast<char*>(actor) + 8, id); }

bool active(void* client) {
    void* actor = localPlayer(client);
    if (!actor || headhide::actorIsUi(actor) || gOff.load()) return false;
    fpm::State s{};
    s.firstPerson = gPerspective.load() == 0;
    s.gliding = flag(actor, 32);
    // not handled yet: sleeping, riptide, swim transition, spyglass
    return fpm::isActive(s);
}

// Fails instead of crashing when a pointer is wrong.
bool safeRead(const void* src, void* dst, std::size_t n) {
    iovec local{dst, n}, remote{const_cast<void*>(src), n};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}

// Once per frame: decide what to draw from the held item and settings.
// Held-item read is OFF: calling the carried-item vtable slot while the world loads
// crashed the game (crash on world load, v0.5 onward). Hands/items modes need it back.
constexpr bool kReadHeldItem = false;

void updateMode(void* client) {
    void* actor = kReadHeldItem ? localPlayer(client) : nullptr;
    std::string name;
    if (actor && !headhide::actorIsUi(actor)) {
        auto vt = *reinterpret_cast<void***>(actor);
        // LocalPlayer vtable +0x270 = getCarriedItem (checked against the 26.62 binary)
        void* stack = reinterpret_cast<void* (*)(void*)>(vt[0x270 / 8])(actor);
        // gItemName returns a HashedString*: hash first, text after it
        if (stack) name = fpm::hashedStringName(gItemName(stack), safeRead);
    }
    if (name == "air" || name == "minecraft:air") name.clear();

    std::lock_guard lock(gLock);
    gHeld = name;
    const bool listed = fpm::listHas(gCfg.autoVanillaHands, name);
    int mode = gCfg.handsMode;
    if (gCfg.dynamicMode && gPitch.load() > 30.0f) mode = fpm::kHandsOff;
    const bool vanilla = listed || mode == fpm::kHandsAll || mode == fpm::kHandsDouble ||
                         (mode == fpm::kHandsItems && !name.empty());
    gOff = !gCfg.enabled || fpm::listHas(gCfg.disableItems, name);
    gVanillaHands = vanilla;
    gHideArms = vanilla && (listed || mode != fpm::kHandsDouble);
}

// Column-major view matrix: move the camera by a yaw-relative world offset.
void moveCamera(float* v, float right, float up, float forward) {
    float rx = v[0], rz = v[8];                 // camera right, always horizontal
    const float len = std::sqrt(rx * rx + rz * rz);
    if (!(len > 0.001f)) return;
    rx /= len; rz /= len;
    const float dx = right * rx + forward * rz; // forward = up x right
    const float dz = right * rz - forward * rx;
    for (int r = 0; r < 3; ++r) v[12 + r] -= v[r] * dx + v[4 + r] * up + v[8 + r] * dz;
}

void hSetupCamera(void* self, void* camera, float dt) {
    crumbOnce(gSeenCamera, "first call: camera setup");
    oSetupCamera(self, camera, dt); // vanilla rebuilds the matrices every call
    if (!self || !camera) return;
    auto* base = static_cast<char*>(self);
    const unsigned call = gCamCalls.fetch_add(1);
    const bool report = call % 120 == 0 && gCamDumps.load() > 0;
    if (report) --gCamDumps;
    auto& log = pl::log::Logger::getOrCreate("FPM");
    // gClient comes from renderPlayerModel, which is known to work on device
    void* field = *reinterpret_cast<void**>(base + 0x10F8);
    void* client = gClient.load();
    if (report) log.info("cam call={} clientField={} gClient={} active={}", call, field, client,
                         client != nullptr && active(client));
    if (!client) return;
    float* view = gMatrixTop(camera);
    if (!view) return;
    const float sinDown = view[6] < -1.0f ? -1.0f : view[6] > 1.0f ? 1.0f : view[6];
    gPitch = std::asin(sinDown) * 57.29578f;
    if (!active(client)) return;
    void* actor = localPlayer(client);
    const bool sneaking = flag(actor, 1), riding = flag(actor, 2);
    float right, up, forward;
    {
        std::lock_guard lock(gLock);
        right = gCfg.camOffX / 100.0f;
        up = gCfg.camOffY / 100.0f;
        forward = 0.0f;
    }
    float* cached = reinterpret_cast<float*>(base + 0xEB0);
    if (report) log.info("cam offset r={} u={} f={} view=({},{},{}) cached=({},{},{})", right, up, forward,
                         view[12], view[13], view[14], cached[12], cached[13], cached[14]);
    moveCamera(view, right, up, forward);
    moveCamera(cached, right, up, forward);
    if (report) log.info("cam after view=({},{},{})", view[12], view[13], view[14]);
    gCameraDeps(camera);
}

bool hDitherMobs(void* options) {
    { std::lock_guard lock(gLock); if (gCfg.enabled && gCfg.noDither) return false; }
    return oDitherMobs(options);
}

int hPerspective(const void* api) {
    crumbOnce(gSeenPerspective, "first call: perspective");
    int v = oPerspective(api);
    if (api) gClient = *reinterpret_cast<void* const*>(static_cast<const char*>(api) + 8);
    gPerspective = v;
    return v;
}
bool hRenderModel(void* client) {
    crumbOnce(gSeenRender, "first call: render player model");
    if (++gRenderFrames % 600 == 0) crumb("alive: 600 more render frames");
    gClient = client;
    bool v = oRenderModel(client);
    updateMode(client);
    if (!active(client)) return v;
    return tCrosshairDepth == 0; // false inside crosshair pass, so it still draws
}
void hCrosshair(void* a, void* b, void* c, void* d, int e) {
    ++tCrosshairDepth;
    oCrosshair(a, b, c, d, e);
    --tCrosshairDepth;
}
bool hHandObjects(void* screen, void* levelRenderer) {
    crumbOnce(gSeenHands, "first call: first-person objects");
    if (screen && !gVanillaHands.load() && active(*reinterpret_cast<void**>(static_cast<char*>(screen) + 0x1A0)))
        return false; // FPM default: vanilla hands OFF
    return oHandObjects(screen, levelRenderer);
}
// Read-only: logs name, matrix translation row and the +0x70 fields of each bone.
void dumpBones(void* vec) {
    static std::atomic<unsigned> calls{0};
    if (calls.fetch_add(1) % 300 != 0 || gBoneDumps.load() <= 0) return;
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!v->begin || v->end <= v->begin) return;
    const std::size_t bytes = v->end - v->begin;
    if (bytes % headhide::kBoneStride || bytes / headhide::kBoneStride > headhide::kMaxBones) return;
    --gBoneDumps;
    auto& log = pl::log::Logger::getOrCreate("FPM");
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        const std::string name = fpm::hashedStringName(b + headhide::kBoneHash, safeRead) /* hash +8, text +0x10 */;
        float m[4], w[10];
        std::memcpy(m, b + headhide::kBoneMatrix + 0x30, sizeof m);
        std::memcpy(w, b + headhide::kBoneWorld, sizeof w);
        log.info("bone {} m=({},{},{},{}) w=({},{},{} | {},{},{} | {},{},{},{})", name, m[0], m[1], m[2], m[3],
                 w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9]);
    }
}
// Fixed arm pose, values from the device log (standard geometry):
// position (-5,-2,0) right / (5,-2,0) left, rotation 0, scale 1. Absolute writes only.
void resetArmRotation(void* vec) {
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!v->begin || v->end <= v->begin) return;
    const std::size_t bytes = v->end - v->begin;
    if (bytes % headhide::kBoneStride || bytes / headhide::kBoneStride > headhide::kMaxBones) return;
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        const bool right = headhide::boneNameIs(b, "rightarm") || headhide::boneNameIs(b, "rightArm");
        if (!right && !headhide::boneNameIs(b, "leftarm") && !headhide::boneNameIs(b, "leftArm")) continue;
        float t[9]; // position, rotation, scale
        std::memcpy(t, b + headhide::kBoneWorld, sizeof t);
        const bool collapsed = t[6] == 0.0f && t[7] == 0.0f && t[8] == 0.0f;
        // some skeletons in the log keep x = 0 here (pivot lives in the parent): leave those at 0
        if (collapsed || t[0] != 0.0f) t[0] = right ? -5.0f : 5.0f;
        t[1] = -2.0f; t[2] = 0.0f;
        t[3] = t[4] = t[5] = 0.0f;
        t[6] = t[7] = t[8] = 1.0f;
        std::memcpy(b + headhide::kBoneWorld, t, sizeof t);
    }
}
// Same technique as Byak's FirstPersonBody: push waist and legs back (+Z = behind).
// Added on top of the animated value (sneaking moves the legs), and remembered
// per bone so a cached transform is never offset twice.
// Arms, sleeves and armor are not drawn: their geometry scale is zeroed every frame
// (absolute writes, so it never stacks or flickers). Positions and animation are kept, and
// held items are never touched. Collapsing the whole matrix instead zeroed the item bones
// and froze the arms, which crashed when holding an item.
void hideArmBones(void* vec) {
    crumbOnce(gSeenArmHide, "first use: arm hide");
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!v->begin || v->end <= v->begin) return;
    const std::size_t bytes = v->end - v->begin;
    if (bytes % headhide::kBoneStride || bytes / headhide::kBoneStride > headhide::kMaxBones) return;
    const float zero = 0.0f;
    const float zeros3[3] = {0.0f, 0.0f, 0.0f};
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        bool match = false;
        for (const char* name : {"leftArm", "rightArm", "leftarm", "rightarm", "leftSleeve", "rightSleeve",
                                 "leftsleeve", "rightsleeve", "leftArmArmor", "rightArmArmor",
                                 "leftarmarmor", "rightarmarmor"})
            match = match || headhide::boneNameIs(b, name);
        if (!match) continue;
        // 3x3 part of the row-major matrix (translation row kept), then world scale
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                std::memcpy(b + headhide::kBoneMatrix + r * 0x10 + c * sizeof(float), &zero, sizeof zero);
        std::memcpy(b + headhide::kBoneWorld + 6 * sizeof(float), zeros3, sizeof zeros3);
    }
}

void moveBodyBack(void* vec, float units) {
    crumbOnce(gSeenBodyPush, "first use: body push");
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!v->begin || v->end <= v->begin) return;
    const std::size_t bytes = v->end - v->begin;
    if (bytes % headhide::kBoneStride || bytes / headhide::kBoneStride > headhide::kMaxBones) return;
    struct Seen { float original, written; };
    thread_local std::unordered_map<const char*, Seen> seen;
    if (seen.size() > 512) seen.clear();
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        bool match = false;
        for (const char* name : {"waist", "leftleg", "rightleg", "leftLeg", "rightLeg"})
            match = match || headhide::boneNameIs(b, name);
        if (!match) continue;
        char* at = b + headhide::kBoneWorld + 2 * sizeof(float);
        float z;
        std::memcpy(&z, at, sizeof z);
        const auto it = seen.find(b);
        const float original = it != seen.end() && it->second.written == z ? it->second.original : z;
        const float result = original + units;
        std::memcpy(at, &result, sizeof result);
        seen[b] = {original, result};
    }
}
void* hBones(void* self, int hierarchy, int missingOk) {
    crumbOnce(gSeenBones, "first call: bone orientations");
    void* vec = oBones(self, hierarchy, missingOk);
    void* client = gClient.load();
    if (vec && self && active(client) && headhide::animHoldsActor(self, localPlayer(client)))
    {
        dumpBones(vec); // before anything is hidden
        headhide::hideHeadBones(vec);
        auto hide = [&](std::initializer_list<const char*> bones) {
            for (const char* bone : bones) headhide::hideNamedBone(vec, bone);
        };
        bool jacket, sleeves, pants, fixArms;
        {
            std::lock_guard lock(gLock);
            fixArms = gCfg.fixArms;
            jacket = gCfg.hideJacket; sleeves = gCfg.hideSleeves; pants = gCfg.hidePants;
        }
        {
            void* actor = localPlayer(client);
            const bool sneaking = flag(actor, 1), riding = flag(actor, 2);
            float blocks;
            {
                std::lock_guard lock(gLock);
                blocks = riding ? fpm::kVehicle + gCfg.sitXOffset / 100.0f
                       : sneaking ? fpm::kSneak + gCfg.sneakXOffset / 100.0f
                                  : fpm::kStand + gCfg.xOffset / 100.0f;
            }
            moveBodyBack(vec, fpm::toModelUnits(blocks));
        }
        if (fixArms && !gHideArms.load()) resetArmRotation(vec);
        if (gHideArms.load()) hideArmBones(vec);
        if (jacket) hide({"jacket"});
        if (sleeves) hide({"leftSleeve", "rightSleeve", "leftsleeve", "rightsleeve"});
        if (pants) hide({"leftPants", "rightPants", "leftpants", "rightpants"});
    }
    return vec;
}

struct Entry { const char* name; const char* sig; void* detour; void** original; void* target; };

Entry gHooks[] = {
 {"perspective",
  "FD 7B BF A9 FD 03 00 91 00 04 40 F9 08 00 40 F9 08 B5 42 F9 00 01 3F D6 08 00 40 F9 01 E5 41 F9 FD 7B C1 A8 20 00 1F D6",
  (void*)hPerspective, (void**)&oPerspective, nullptr},
 {"renderPlayerModel",
  "FF C3 01 D1 FD 7B 04 A9 F5 2B 00 F9 F4 4F 06 A9 FD 03 01 91 55 D0 3B D5 A8 16 40 F9 A8 83 1F F8 00 D4 40 F9 08 00 40 F9",
  (void*)hRenderModel, (void**)&oRenderModel, nullptr},
 {"crosshair",
  "E9 23 B9 6D FD 7B 01 A9 FC 6F 02 A9 FA 67 03 A9 F8 5F 04 A9 F6 57 05 A9 F4 4F 06 A9 FD 43 00 91 FF 43 12 D1 5C D0 3B D5 F4 03 00 AA",
  (void*)hCrosshair, (void**)&oCrosshair, nullptr},
 {"firstPersonObjects",
  "FF 83 01 D1 FD 7B 03 A9 F5 23 00 F9 F4 4F 05 A9 FD C3 00 91 55 D0 3B D5 F3 03 00 AA A8 16 40 F9 A8 83 1F F8 08 C8 40 F9",
  (void*)hHandObjects, (void**)&oHandObjects, nullptr},
 {"setupCamera",
  "FF 03 04 D1 EE 3B 00 FD ED 33 08 6D EB 2B 09 6D E9 23 0A 6D FD 7B 0B A9 FA 67 0C A9 F8 5F 0D A9 F6 57 0E A9 F4 4F 0F A9 FD C3 02 91 59 D0 3B D5 F3 03 00 AA E0 03 01 AA 28 17 40 F9 F7 03 01 AA",
  (void*)hSetupCamera, (void**)&oSetupCamera, nullptr},
 {"ditherMobs",
  "FD 7B BF A9 FD 03 00 91 08 00 40 F9 A1 47 80 52 08 09 40 F9 00 01 3F D6 FD 7B C1 A8 ?? ?? ?? 14",
  (void*)hDitherMobs, (void**)&oDitherMobs, nullptr},
 {"getBoneOrientations",
  "FD 7B BF A9 FD 03 00 91 09 70 41 F9 69 06 00 B4 20 01 67 9E 28 7C 40 93 00 58 20 0E 00 38 30 2E 0C 00 26 1E 9F 05 00 F1",
  (void*)hBones, (void**)&oBones, nullptr},
};
constexpr const char* kActorFlagSig = "09 04 40 F9 6A DE 84 52 8A CE B8 72 2B A1 43 A9";

template <class T>
bool resolve(T& out, const char* sig) {
    out = reinterpret_cast<T>(pl::memory::resolveSignature(sig, kGame));
    return out != nullptr;
}

fpm::menu::Link gMenu;
constexpr const char* kMenuId = "fpmbedrock.main";

std::string jq(std::string_view s) { return "\"" + std::string(s) + "\""; }
fpm::Settings snapshot() { std::lock_guard lock(gLock); return gCfg; }

std::string node(std::string_view key, std::string_view title, std::string_view category,
                 std::string_view type, const std::string& current, const std::string& def,
                 const std::string& extra = {}) {
    return "{\"id\":" + jq(key) + ",\"key\":" + jq(key) + ",\"title\":" + jq(title) +
           ",\"category\":" + jq(category) + ",\"type\":" + jq(type) +
           ",\"default_value\":" + jq(def) + ",\"current_value\":" + jq(current) + extra + "}";
}

struct Row { const char *key, *title, *category; int lo, hi; };
constexpr Row kRows[] = {
    {"enabled", "Enabled", "general", 0, 0},
    {"enabledByDefault", "Enabled on game start", "general", 0, 0},
    {"noDither", "Disable mob dithering", "general", 0, 0},
    {"openUi", "Open item & settings screen", "general", 0, 0},
    {"xOffset", "Body offset: standing (cm)", "offset", -40, 40},
    {"sneakXOffset", "Body offset: sneaking (cm)", "offset", -40, 40},
    {"sitXOffset", "Body offset: sitting (cm)", "offset", -40, 40},
    {"camOffX", "Camera right (cm, 0 = default)", "offset", -100, 100},
    {"camOffY", "Camera up (cm, 0 = default)", "offset", -100, 100},
    {"handsMode", "Vanilla Hands (0 off, 1 all, 2 double, 3 items)", "hands", 0, 3},
    {"dynamicMode", "Dynamic hands", "hands", 0, 0},
    {"fixArms", "Fixed arm pose", "hands", 0, 0},
    {"hideJacket", "Hide jacket", "layers", 0, 0},
    {"hideSleeves", "Hide sleeves", "layers", 0, 0},
    {"hidePants", "Hide pants", "layers", 0, 0},
};

std::string valueOf(fpm::Settings c, std::string_view key) {
    const std::string all = "\n" + c.dump(), tag = "\n" + std::string(key) + "=";
    const auto at = all.find(tag);
    if (at == std::string::npos) return "false";
    const auto from = at + tag.size();
    return all.substr(from, all.find('\n', from) - from);
}

std::string buildSchema(const fpm::Settings& c) {
    std::string nodes;
    for (const Row& r : kRows) {
        const bool slider = r.lo != r.hi;
        if (std::string_view(r.key) == "openUi") {
            nodes += (nodes.empty() ? "" : ",") + node(r.key, r.title, r.category, "button", "", "");
            continue;
        }
        const std::string extra = slider ? ",\"min_value\":" + jq(std::to_string(r.lo)) +
                                               ",\"max_value\":" + jq(std::to_string(r.hi)) + ",\"step\":\"1\""
                                         : std::string();
        nodes += (nodes.empty() ? "" : ",") +
                 node(r.key, r.title, r.category, slider ? "slider_float" : "toggle", valueOf(c, r.key),
                      valueOf(fpm::Settings{}, r.key), extra);
    }
    return "{\"version\":2,\"default_category\":\"general\",\"categories\":["
           "{\"id\":\"general\",\"title\":\"General\"},{\"id\":\"offset\",\"title\":\"Offsets\"},"
           "{\"id\":\"hands\",\"title\":\"Hands\"},{\"id\":\"layers\",\"title\":\"Layers\"}],"
           "\"nodes\":[" + nodes + "]}";
}

// Every change, from the menu or the dex screen, goes through here.
void applySetting(std::string_view key, std::string_view value) {
    {
        std::lock_guard lock(gLock);
        if (!gCfg.set(key, value)) return;
        if (!gCfg.save(gCfgPath)) pl::log::Logger::getOrCreate("FPM").error("cannot save {}", gCfgPath);
    }
    pl::log::Logger::getOrCreate("FPM").info("set {}={}", std::string(key), std::string(value));
    gMenu.setSchema(kMenuId, buildSchema(snapshot()));
}

void openScreen() {
    crumb("settings screen: open requested");
    const fpm::ui::Callbacks cb{
        [] { return snapshot().dump(); },
        [] { std::lock_guard lock(gLock); return gHeld; },
        [](const std::string& k, const std::string& v) { applySetting(k, v); },
    };
    if (!fpm::ui::open(cb)) pl::log::Logger::getOrCreate("FPM").error("cannot open the settings screen");
}

void onConfig(std::string_view, std::string_view key, std::string_view value) {
    crumb((std::string("setting: ") + std::string(key) + "=" + std::string(value)).c_str());
    if (key == "openUi") openScreen();
    else applySetting(key, value);
}
void onToggle(std::string_view, bool on) { applySetting("enabled", on ? "true" : "false"); }

class FpmMod {
public:
    bool load() {
        GlossInit(true);
        const std::filesystem::path modDir = mSelf.getModDir();
        std::error_code ec;
        std::filesystem::create_directories(modDir, ec);
        gCrumbPath = (modDir / "fpm_log.txt").string();
        if (std::FILE* f = std::fopen(gCrumbPath.c_str(), "w")) std::fclose(f); // new session
        crumb("load: start");
        const std::filesystem::path dir = mSelf.getConfigDir();
        std::filesystem::create_directories(dir, ec);
        gCfgPath = (dir / "fpm.cfg").string();
        gCfg.load(gCfgPath);
        crumb("load: settings read");
        crumb("load: resolving signatures");
        if (!resolve(gActorFlag, kActorFlagSig)) return fail("actorFlag");
        if (!resolve(gMatrixTop, "0A ?? 42 A9 E8 03 00 AA 0B 04 40 F9 29 01 0A 8B")) return fail("matrixTop");
        if (!resolve(gCameraDeps, "FF 43 05 D1 FD 7B 11 A9 FC 93 00 F9 F6 57 13 A9 F4 4F 14 A9 FD 43 04 91 55 D0 3B D5 F3 03 00 AA A8 16 40 F9 A8 83 1F F8 ?? ?? ?? ?? E8 03 01 91 ?? ?? ?? ?? E0 07 42 AD 76 F2 04 91 E3 33 40 FD")) return fail("cameraDeps");
        if (!resolve(gItemName, "FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 08 04 40 F9 28 01 00 B4 13 01 40 F9 F3 00 00 B4 E0 03 13 AA")) return fail("itemName");
        for (auto& h : gHooks) {
            h.target = reinterpret_cast<void*>(pl::memory::resolveSignature(h.sig, kGame));
            if (!h.target) return fail(h.name); // all or nothing
        }
        registerMenu(); // non-fatal: a missing menu never stops the hooks
        return true;
    }
    bool enable() {
        crumb("enable: start");
        for (auto& h : gHooks) {
            crumb(h.name);
            if (pl::memory::hook(h.target, h.detour, h.original) != 0) {
                disable();
                return fail(h.name);
            }
        }
        crumb("enable: all hooks installed");
        return true;
    }
    bool disable() {
        for (auto& h : gHooks)
            if (h.target && *h.original) {
                pl::memory::unhook(h.target, h.detour);
                *h.original = nullptr;
            }
        return true;
    }
    bool unload() { crumb("unload"); gMenu.disconnect(); return disable(); }
    pl::mod::NativeMod& mSelf = *pl::mod::NativeMod::current();

    void registerMenu() {
        if (!gMenu.connect()) {
            pl::log::Logger::getOrCreate("FPM").warn("mod menu not available; settings still come from fpm.cfg");
            return;
        }
        const fpm::Settings c = snapshot();
        fpm::menu::ModuleInfo info;
        info.moduleId = kMenuId;
        info.displayName = "First Person Model";
        info.description = "Settings as in Java FPM. Item lists are on the settings screen.";
        info.modId = mSelf.getId();
        info.defaultEnabled = c.enabled;
        info.hideInHudEditor = true;
        info.onToggle = onToggle;
        info.onConfigChanged = onConfig;
        using T = fpm::menu::ConfigType;
        for (const Row& r : kRows) {
            const bool slider = r.lo != r.hi;
            const T type = std::string_view(r.key) == "openUi" ? T::Button : slider ? T::SliderFloat : T::Toggle;
            info.configs.push_back({r.key, r.title, type, valueOf(c, r.key),
                                    slider ? std::to_string(r.lo) : "", slider ? std::to_string(r.hi) : "", ""});
        }
        if (!gMenu.registerModule(info, buildSchema(c))) {
            gMenu.disconnect();
            pl::log::Logger::getOrCreate("FPM").warn("mod menu registration failed; settings still come from fpm.cfg");
        }
    }
    static bool fail(const char* what) {
        pl::log::Logger::getOrCreate("FPM").error("failed: {}", what);
        return false;
    }
};
FpmMod& getModInstance() { static FpmMod mod; return mod; }
}
PL_REGISTER_MOD(FpmMod, getModInstance())
