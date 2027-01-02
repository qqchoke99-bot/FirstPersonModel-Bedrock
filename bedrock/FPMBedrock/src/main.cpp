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
std::string gCfgPath;
std::atomic<bool> gOff{false}, gVanillaHands{false}, gHideArms{false};
std::atomic<float> gPitch{0.0f}; // degrees, positive = looking down
std::atomic<float> gHeadPitch{0.0f};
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

bool (*gIsRiding)(void*);
bool flag(void* actor, int id) { return gActorFlag(static_cast<char*>(actor) + 8, id); }

bool active(void* client) {
    void* actor = localPlayer(client);
    if (!actor || headhide::actorIsUi(actor) || gOff.load()) return false;
    fpm::State s{};
    s.firstPerson = gPerspective.load() == 0;
    // flag ids read from the game's own Molang queries (26.62)
    s.gliding = flag(actor, 32);
    s.sleeping = flag(actor, 76);
    if (flag(actor, 4)) {
        std::lock_guard lock(gLock);
        s.scoping = fpm::listHas("spyglass", gHeld);
    }
    // not handled yet: riptide, swim transition
    return fpm::isActive(s);
}

// Fails instead of crashing when a pointer is wrong.
bool safeRead(const void* src, void* dst, std::size_t n) {
    iovec local{dst, n}, remote{const_cast<void*>(src), n};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}

// The item also stores "namespace:name" near its short name; find it with safe reads only.
std::string fullName(const void* ref, const std::string& shortName) {
    static std::unordered_map<std::string, std::string> cache;
    static const void* lastRef = nullptr;
    const auto hit = cache.find(shortName);
    if (hit != cache.end() && ref == lastRef) return hit->second;
    lastRef = ref;
    const std::string tail = ":" + shortName;
    for (int off = -0x80; off <= 0x180; off += 8) {
        const std::string s = fpm::hashedStringName(static_cast<const char*>(ref) + off, safeRead);
        if (s.size() > tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0)
            return cache[shortName] = s;
    }
    return cache[shortName] = shortName;
}

// Once per frame: decide what to draw from the held item and settings.

void updateMode(void* client) {
    // getCarriedItem (26.62) follows actor+0x590 -> +0xB8 -> vtable without null checks, so
    // wait for a settled world and check that chain first. Off again after every restart.
    static unsigned frames = 0;
    bool wanted;
    { std::lock_guard lock(gLock); wanted = gCfg.readHeld; }
    frames = localPlayer(client) ? frames + 1 : 0;
    void* actor = wanted && frames > 300 ? localPlayer(client) : nullptr;
    if (actor) {
        void *inventory = nullptr, *container = nullptr, *table = nullptr;
        if (!safeRead(static_cast<char*>(actor) + 0x590, &inventory, sizeof inventory) || !inventory ||
            !safeRead(static_cast<char*>(inventory) + 0xB8, &container, sizeof container) || !container ||
            !safeRead(container, &table, sizeof table) || !table)
            actor = nullptr;
    }
    std::string name;
    if (actor && !headhide::actorIsUi(actor)) {
        auto vt = *reinterpret_cast<void***>(actor);
        // LocalPlayer vtable +0x270 = getCarriedItem (checked against the 26.62 binary)
        void* stack = reinterpret_cast<void* (*)(void*)>(vt[0x270 / 8])(actor);
        // gItemName returns a HashedString*: hash first, text after it
        if (stack) {
            const void* ref = gItemName(stack);
            name = fpm::hashedStringName(ref, safeRead);
            if (!name.empty() && name.find(':') == std::string::npos) name = fullName(ref, name);
        }
    }
    if (name == "air" || name == "minecraft:air") name.clear();

    std::lock_guard lock(gLock);
    gHeld = name;
    if (!name.empty() && (',' + gCfg.seenItems + ',').find(',' + name + ',') == std::string::npos &&
        gCfg.seenItems.size() < 4000) {
        gCfg.seenItems += (gCfg.seenItems.empty() ? "" : ",") + name;
        gCfg.save(gCfgPath); // only when a new item shows up
    }
    const int rule = fpm::itemState(gCfg, name); // 0 normal, 1 vanilla hands, 2 disable
    const bool listed = rule == 1;
    int mode = gCfg.handsMode;
    if (gCfg.dynamicMode && (std::fabs(gHeadPitch.load()) > 0.5f ? gHeadPitch.load() : gPitch.load()) > 30.0f) mode = fpm::kHandsOff;
    const bool vanilla = listed || mode == fpm::kHandsAll || mode == fpm::kHandsDouble ||
                         (mode == fpm::kHandsItems && !name.empty());
    const bool swimming = actor && !headhide::actorIsUi(actor) && flag(actor, 57);
    gOff = !gCfg.enabled || rule == 2;
    const bool hands = vanilla && !(gCfg.skipSwimming && swimming && !listed);
    gVanillaHands = hands;
    gHideArms = hands && (listed || mode != fpm::kHandsDouble);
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

// The matrix edit never reached the screen on device, so this only reads the pitch.
// Camera offsets are applied by moving the body the opposite way (see moveBody).
void hSetupCamera(void* self, void* camera, float dt) {
    crumbOnce(gSeenCamera, "first call: camera setup");
    oSetupCamera(self, camera, dt);
    if (!camera) return;
    if (const float* view = gMatrixTop(camera)) {
        const float v = view[6] < -1.0f ? -1.0f : view[6] > 1.0f ? 1.0f : view[6];
        gPitch = std::asin(v) * 57.29578f;
    }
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
bool validBones(const headhide::BoneVector* v) {
    if (!v->begin || v->end <= v->begin) return false;
    const std::size_t bytes = v->end - v->begin;
    return bytes % headhide::kBoneStride == 0 && bytes / headhide::kBoneStride <= headhide::kMaxBones;
}

bool isAny(char* bone, std::initializer_list<const char*> names) {
    for (const char* name : names)
        if (headhide::boneNameIs(bone, name)) return true;
    return false;
}

// Bedrock poses the local arms with its first-person animation. The legs still use the
// third-person walk, and a walking arm moves with the opposite leg at ~0.7 of its angle.
// Only absolute values are written, so nothing accumulates.
void swingArms(void* vec, bool holding) {
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!validBones(v)) return;
    float leftLeg = 0.0f, rightLeg = 0.0f;
    bool legs = false;
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        float* out = isAny(b, {"leftleg", "leftLeg"}) ? &leftLeg
                   : isAny(b, {"rightleg", "rightLeg"}) ? &rightLeg : nullptr;
        if (!out) continue;
        std::memcpy(out, b + headhide::kBoneWorld + 0x0C, sizeof *out); // rotation x, degrees
        legs = true;
    }
    if (!legs) return;
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        const bool right = isAny(b, {"rightarm", "rightArm"});
        if (!right && !isAny(b, {"leftarm", "leftArm"})) continue;
        float t[6]; // position, rotation
        std::memcpy(t, b + headhide::kBoneWorld, sizeof t);
        if (t[0] != 0.0f) t[0] = right ? -5.0f : 5.0f;
        t[1] = -2.0f;
        t[2] = 0.0f;
        t[3] = (right ? leftLeg : rightLeg) * 0.7f;
        if (right && holding) t[3] = t[3] * 0.5f - 18.0f; // vanilla third-person hold
        t[4] = t[5] = 0.0f;
        std::memcpy(b + headhide::kBoneWorld, t, sizeof t);
    }
}

// Stop parts from being visible by scale alone: position and rotation stay animated.
// The original scale is remembered and put back, because transforms can be cached.
void setVisible(void* vec, std::initializer_list<const char*> names, bool visible) {
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!validBones(v)) return;
    struct Scale { float v[3]; };
    thread_local std::unordered_map<const char*, Scale> saved;
    if (saved.size() > 512) saved.clear();
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        if (!isAny(b, names)) continue;
        char* at = b + headhide::kBoneWorld + 0x18;
        Scale now;
        std::memcpy(now.v, at, sizeof now);
        const bool zero = now.v[0] == 0.0f && now.v[1] == 0.0f && now.v[2] == 0.0f;
        if (!visible) {
            if (!zero) saved[b] = now;
            const Scale none{};
            std::memcpy(at, &none, sizeof none);
        } else if (const auto it = saved.find(b); it != saved.end()) {
            if (zero) std::memcpy(at, &it->second, sizeof(Scale));
            saved.erase(it);
        }
    }
}

// Moves (and resizes) the body relative to the camera through the two roots: waist and legs.
// Written as original * size + shift, with the original remembered per bone, so a cached
// transform is never shifted twice.
void moveBody(void* vec, float dx, float dy, float dz, float size) {
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!validBones(v)) return;
    struct Seen { float original[9], written[9]; };
    thread_local std::unordered_map<const char*, Seen> seen;
    if (seen.size() > 512) seen.clear();
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        if (!isAny(b, {"waist", "leftleg", "rightleg", "leftLeg", "rightLeg"})) continue;
        char* at = b + headhide::kBoneWorld;
        Seen now;
        std::memcpy(now.original, at, sizeof now.original);
        const auto it = seen.find(b);
        if (it != seen.end() && std::memcmp(it->second.written, now.original, sizeof now.original) == 0)
            std::memcpy(now.original, it->second.original, sizeof now.original);
        std::memcpy(now.written, now.original, sizeof now.written);
        float* t = now.written; // position, rotation, scale
        t[0] = t[0] * size + dx;
        t[1] = t[1] * size + dy;
        t[2] = t[2] * size + dz;
        for (int i = 6; i < 9; ++i) t[i] *= size;
        std::memcpy(at, now.written, sizeof now.written);
        seen[b] = now;
    }
}

// Held items with their own geometry are separate skeletons without any body bone.
bool isItemSkeleton(void* vec) {
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!validBones(v)) return false;
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride)
        if (isAny(b, {"waist", "body", "head", "leftleg", "rightleg", "leftLeg", "rightLeg", "bodyarmor",
                      "bodyArmor", "helmet", "leftlegarmor", "rightlegarmor", "leftbootarmor", "rightbootarmor"}))
            return false;
    return true;
}

void setAllVisible(void* vec, bool visible) {
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!validBones(v)) return;
    struct Scale { float v[3]; };
    thread_local std::unordered_map<const char*, Scale> saved;
    if (saved.size() > 1024) saved.clear();
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride) {
        char* at = b + headhide::kBoneWorld + 0x18;
        Scale now;
        std::memcpy(now.v, at, sizeof now);
        const bool zero = now.v[0] == 0.0f && now.v[1] == 0.0f && now.v[2] == 0.0f;
        if (!visible) {
            if (!zero) saved[b] = now;
            const Scale none{};
            std::memcpy(at, &none, sizeof none);
        } else if (const auto it = saved.find(b); it != saved.end()) {
            if (zero) std::memcpy(at, &it->second, sizeof(Scale));
            saved.erase(it);
        }
    }
}

// Head pitch follows where the player looks (down is positive).
void readHeadPitch(void* vec) {
    auto* v = static_cast<headhide::BoneVector*>(vec);
    if (!validBones(v)) return;
    for (char* b = v->begin; b != v->end; b += headhide::kBoneStride)
        if (isAny(b, {"head"})) {
            float x;
            std::memcpy(&x, b + headhide::kBoneWorld + 0x0C, sizeof x);
            if (x >= -90.5f && x <= 90.5f) gHeadPitch = x;
        }
}
void* hBones(void* self, int hierarchy, int missingOk) {
    crumbOnce(gSeenBones, "first call: bone orientations");
    void* vec = oBones(self, hierarchy, missingOk);
    void* client = gClient.load();
    const bool mine = vec && self && active(client) && headhide::animHoldsActor(self, localPlayer(client));
    const bool item = mine && isItemSkeleton(vec);
    if (item) setAllVisible(vec, !gHideArms.load());
    if (mine && !item)
    {
        dumpBones(vec); // before anything is hidden
        readHeadPitch(vec); // before the head is hidden
        headhide::hideHeadBones(vec);
        bool jacket, sleeves, pants, naturalArms, holding;
        {
            std::lock_guard lock(gLock);
            naturalArms = gCfg.naturalArms;
            holding = !gHeld.empty();
            jacket = gCfg.hideJacket; sleeves = gCfg.hideSleeves; pants = gCfg.hidePants;
        }
        {
            void* actor = localPlayer(client);
            const bool sneaking = flag(actor, 1), riding = gIsRiding(actor);
            float blocks, right, up, size;
            {
                std::lock_guard lock(gLock);
                blocks = riding ? fpm::kVehicle + gCfg.sitXOffset / 100.0f
                       : sneaking ? fpm::kSneak + gCfg.sneakXOffset / 100.0f
                                  : fpm::kStand + gCfg.xOffset / 100.0f;
                const int pose = flag(actor, 57) ? gCfg.camSwimY : riding ? gCfg.camSitY
                                 : sneaking ? gCfg.camSneakY : 0;
                right = gCfg.camOffX / 100.0f;
                up = (gCfg.camOffY + pose) / 100.0f;
                size = gCfg.modelSize / 100.0f;
            }
            if (flag(actor, 57)) blocks = 0.0f; // horizontal model: z is no longer "behind"
            // camera right/up = body left/down; the player's right side is -X in model space
            crumbOnce(gSeenBodyPush, "first use: body push");
            moveBody(vec, fpm::toModelUnits(right), -fpm::toModelUnits(up), fpm::toModelUnits(blocks), size);
        }
        const bool hideArms = gHideArms.load();
        if (hideArms) crumbOnce(gSeenArmHide, "first use: arm hide");
        if (naturalArms && !hideArms) swingArms(vec, holding);
        setVisible(vec, {"leftarm", "rightarm", "leftArm", "rightArm", "leftitem", "rightitem", "leftItem",
                         "rightItem", "leftarmarmor", "rightarmarmor", "leftArmArmor", "rightArmArmor"}, !hideArms);
        setVisible(vec, {"leftsleeve", "rightsleeve", "leftSleeve", "rightSleeve"}, !hideArms && !sleeves);
        setVisible(vec, {"jacket"}, !jacket);
        setVisible(vec, {"leftpants", "rightpants", "leftPants", "rightPants"}, !pants);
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
    {"modelSize", "Body size (%)", "offset", 50, 120},
    {"camSneakY", "Camera up while sneaking", "offset", -150, 150},
    {"camSwimY", "Camera up while swimming", "offset", -150, 150},
    {"camSitY", "Camera up while sitting", "offset", -150, 150},
    {"camSleepY", "Camera up while sleeping", "offset", -150, 150},
    {"skipSwimming", "No vanilla hands while swimming", "hands", 0, 0},
    {"handsMode", "Vanilla Hands (0 off, 1 all, 2 double, 3 items)", "hands", 0, 3},
    {"dynamicMode", "Dynamic hands", "hands", 0, 0},
    {"naturalArms", "Natural arm swing", "hands", 0, 0},
    {"itemRead", "Read held item", "hands", 0, 0},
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
        [](const char* step) { crumb(step); },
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
        if (!resolve(gIsRiding, "FD 7B BF A9 FD 03 00 91 ?? ?? ?? 97 1F 00 00 F1 E0 07 9F 1A FD 7B C1 A8 C0 03 5F D6 09 08 40 F9"))
            return fail("isRiding");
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
