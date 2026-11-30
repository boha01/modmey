// ============================================================
// native-lib.cpp - Ultimate Bypass (Stable & Fixed Signatures)
// ============================================================
#include <jni.h>
#include <thread>
#include <chrono>
#include <atomic>
#include <cinttypes>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <csetjmp>
#include <dlfcn.h>
#include <unistd.h>
#include <android/log.h>

#include "Features.h"
#include "il2cpp/Il2CppApi.h"
#include "kitty/KittyMemory.h"
#if defined(__aarch64__) && __has_include("and64/And64InlineHook.hpp")
#include "and64/And64InlineHook.hpp"
#define USE_A64_HOOK 1
#else
#include "dobby/dobby.h"
#define USE_A64_HOOK 0
#endif

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "ModMenu", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "ModMenu", __VA_ARGS__)

// ============================================================
// SIGSEGV / SIGBUS FAULT SHIELD
// ============================================================
static thread_local sigjmp_buf t_faultJmp;
static thread_local volatile sig_atomic_t t_faultGuarded = 0;
static struct sigaction g_prevSegv{}, g_prevBus{};
static std::atomic<bool> g_shieldInstalled{false};

static void faultSignalHandler(int sig, siginfo_t* info, void* uctx) {
    if (t_faultGuarded) {
        t_faultGuarded = 0;
        F.faultsRecovered.fetch_add(1, std::memory_order_relaxed);
        siglongjmp(t_faultJmp, sig);
    }
    const struct sigaction& prev = (sig == SIGSEGV) ? g_prevSegv : g_prevBus;
    if (prev.sa_flags & SA_SIGINFO) {
        if (prev.sa_sigaction) { prev.sa_sigaction(sig, info, uctx); return; }
    } else {
        if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN && prev.sa_handler != nullptr) {
            prev.sa_handler(sig);
            return;
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void ensureFaultShield() {
    bool expected = false;
    if (!g_shieldInstalled.compare_exchange_strong(expected, true)) return;
    struct sigaction sa{};
    sa.sa_sigaction = faultSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, &g_prevSegv);
    sigaction(SIGBUS,  &sa, &g_prevBus);
}

#define GUARDED_RUN(label, block)                                               \
    do {                                                                        \
        ensureFaultShield();                                                    \
        if (sigsetjmp(t_faultJmp, 1) == 0) {                                    \
            t_faultGuarded = 1;                                                 \
            block                                                               \
            t_faultGuarded = 0;                                                 \
        } else {                                                                \
            t_faultGuarded = 0;                                                 \
            LOGE("[SEGV-SHIELD] recovered fault in %s", (label));               \
        }                                                                       \
    } while (0)

// ============================================================
// STRUCTS & GLOBALS
// ============================================================
struct Quat { float x = 0.f, y = 0.f, z = 0.f, w = 1.f; };

static std::atomic<uintptr_t> g_libBase{0};
static std::atomic<uintptr_t> g_libEnd{0};
static std::atomic<bool> g_initStarted{false};

static char g_spoofHex[33] = "9a4f2c81d7e04b31a8c502e9f1b63d48";
static void refreshSpoofHex(uint32_t seed) {
    static const char hex[] = "0123456789abcdef";
    uint32_t x = seed ? seed : 0xA3C59AC3u;
    for (int i = 0; i < 32; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        g_spoofHex[i] = hex[x & 0xF];
    }
    g_spoofHex[32] = '\0';
}

static Il2CppString* makeSpoofIl2CppString() {
    if (!il2cpp.string_new) return nullptr;
    refreshSpoofHex(F.spoofSeed.load(std::memory_order_relaxed));
    return il2cpp.string_new(g_spoofHex);
}

// ============================================================
// HOOK FUNCTIONS (FIXED SIGNATURES)
// ============================================================
using StaticStrGetter_t = Il2CppString* (*)(const MethodInfo*);
using SettingsGetDev_t  = Il2CppString* (*)(void*, const MethodInfo*);

static StaticStrGetter_t orig_GetDeviceUniqueId = nullptr;
static SettingsGetDev_t  orig_SettingsGetDevId  = nullptr;

static Il2CppString* hook_GetDeviceUniqueId(const MethodInfo* method) {
    if (F.deviceSpoof.load(std::memory_order_relaxed)) {
        if (auto* s = makeSpoofIl2CppString()) return s;
    }
    return orig_GetDeviceUniqueId ? orig_GetDeviceUniqueId(method) : nullptr;
}

static Il2CppString* hook_SettingsGetDeviceId(void* self, const MethodInfo* method) {
    if (F.deviceSpoof.load(std::memory_order_relaxed)) {
        if (auto* s = makeSpoofIl2CppString()) return s;
    }
    return orig_SettingsGetDevId ? orig_SettingsGetDevId(self, method) : nullptr;
}

using WeaponOnUpdate_t    = void (*)(void*, const MethodInfo*);
using RayCast7_t          = void* (*)(void*, Vec3, Vec3, float, int32_t, int32_t, void*, const MethodInfo*);
using RayCast8_t          = void* (*)(void*, Vec3, Vec3, float, int32_t, int32_t, void*, bool, const MethodInfo*);
using ProcessHits6_t      = void (*)(void*, void*, void*, void*, void*, void*, const MethodInfo*);
using WallPenDist_t       = float (*)(void*, void*, float, const MethodInfo*);
using WallPenParams_t     = bool (*)(void*, void*, float*, float*, const MethodInfo*);

static WeaponOnUpdate_t orig_WeaponOnUpdate = nullptr;
static RayCast7_t       orig_RayCast7       = nullptr;
static RayCast8_t       orig_RayCast8       = nullptr;
static ProcessHits6_t   orig_ProcessHits6   = nullptr;
static WallPenDist_t    orig_WallPenDist    = nullptr;
static WallPenParams_t  orig_WallPenParams  = nullptr;

static void hook_WeaponOnUpdate(void* self, float dt, const MethodInfo* m) {
    if (orig_WeaponOnUpdate) orig_WeaponOnUpdate(self, dt, m);
}
static void* hook_RayCast7(void* self, Vec3 origin, Vec3 dir, float dist, int32_t a, int32_t b, void* c, const MethodInfo* m) {
    if (F.bulletWallhack.load(std::memory_order_relaxed) && dist > 0.f && dist < 500.f) dist = 500.f;
    return orig_RayCast7 ? orig_RayCast7(self, origin, dir, dist, a, b, c, m) : nullptr;
}
static void* hook_RayCast8(void* self, Vec3 origin, Vec3 dir, float dist, int32_t a, int32_t b, void* c, bool d, const MethodInfo* m) {
    if (F.bulletWallhack.load(std::memory_order_relaxed) && dist > 0.f && dist < 500.f) dist = 500.f;
    return orig_RayCast8 ? orig_RayCast8(self, origin, dir, dist, a, b, c, d, m) : nullptr;
}
static void hook_ProcessHits6(void* self, void* a, void* b, void* c, void* d, void* e, const MethodInfo* m) {
    if (orig_ProcessHits6) orig_ProcessHits6(self, a, b, c, d, e, m);
}
static float hook_WallPenDist(void* self, void* hit, float dist, const MethodInfo* m) {
    if (F.bulletWallhack.load(std::memory_order_relaxed)) return 9999.f;
    return orig_WallPenDist ? orig_WallPenDist(self, hit, dist, m) : dist;
}
static bool hook_WallPenParams(void* self, void* mat, float* outLoss, float* outDist, const MethodInfo* m) {
    if (F.bulletWallhack.load(std::memory_order_relaxed)) {
        if (outLoss) *outLoss = 0.f;
        if (outDist) *outDist = 9999.f;
        return true;
    }
    return orig_WallPenParams ? orig_WallPenParams(self, mat, outLoss, outDist, m) : false;
}

using CameraSetFov_t   = void (*)(void*, float, const MethodInfo*);
using CameraGetFov_t   = float (*)(void*, const MethodInfo*);
using UnivCamRot_t     = void (*)(void*, float, float, const MethodInfo*);
using SwitchListener_t = void (*)(void*, void*, const MethodInfo*);
using VoidUpdate_t     = void (*)(void*, const MethodInfo*);
using SystemUpdate_t   = void (*)(void*, float, const MethodInfo*);

static CameraSetFov_t   orig_CameraSetFov      = nullptr;
static CameraGetFov_t   orig_CameraGetFov      = nullptr;
static UnivCamRot_t     orig_UnivCamRot        = nullptr;
static SystemUpdate_t   orig_CamFollowPed      = nullptr;
static SystemUpdate_t   orig_CamFollowVeh      = nullptr;
static SystemUpdate_t   orig_CamPlacement      = nullptr;
static SwitchListener_t orig_SwitchListener    = nullptr;

static void hook_CameraSetFov(void* self, float fov, const MethodInfo* m) {
    if (F.fovOverride.load(std::memory_order_relaxed)) fov = F.fov.load(std::memory_order_relaxed);
    if (orig_CameraSetFov) orig_CameraSetFov(self, fov, m);
}
static float hook_CameraGetFov(void* self, const MethodInfo* m) {
    if (F.fovOverride.load(std::memory_order_relaxed)) return F.fov.load(std::memory_order_relaxed);
    return orig_CameraGetFov ? orig_CameraGetFov(self, m) : 60.f;
}
static void hook_UnivCamRot(void* self, float x, float y, const MethodInfo* m) {
    if (orig_UnivCamRot) orig_UnivCamRot(self, x, y, m);
}
static void hook_CamFollowPed(void* self, float dt, const MethodInfo* m) {
    if (F.freeCam.load(std::memory_order_relaxed)) return;
    if (orig_CamFollowPed) orig_CamFollowPed(self, dt, m);
}
static void hook_CamFollowVeh(void* self, float dt, const MethodInfo* m) {
    if (F.freeCam.load(std::memory_order_relaxed)) return;
    if (orig_CamFollowVeh) orig_CamFollowVeh(self, dt, m);
}
static void hook_CamPlacement(void* self, float dt, const MethodInfo* m) {
    if (F.freeCam.load(std::memory_order_relaxed)) return;
    if (orig_CamPlacement) orig_CamPlacement(self, dt, m);
}
static void hook_SwitchListener(void* self, void* target, const MethodInfo* m) {
    if (orig_SwitchListener) orig_SwitchListener(self, target, m);
}

using BoolGetter_t     = bool (*)(void*, const MethodInfo*);
using CanEnterState_t  = bool (*)(void*, void*, const MethodInfo*);
using FallDamageFn_t   = float (*)(void*, float, const MethodInfo*);
using StateMachOp_t    = void (*)(void*, void*, const MethodInfo*);
using StateMachTry_t   = bool (*)(void*, void*, const MethodInfo*);

static VoidUpdate_t    orig_CharActorUpdate     = nullptr;
static VoidUpdate_t    orig_CharActorPostSim    = nullptr;
static VoidUpdate_t    orig_CharActorPreSim     = nullptr;
static BoolGetter_t    orig_CharIsStable        = nullptr;
static BoolGetter_t    orig_CharIsGrounded      = nullptr;
static VoidUpdate_t    orig_CharForceNotGround  = nullptr;
static VoidUpdate_t    orig_CharActorLateUpdate = nullptr;
static FallDamageFn_t  orig_KnockoutFallDamage  = nullptr;
static CanEnterState_t orig_FallStateCanEnter    = nullptr;
static StateMachOp_t   orig_StateForceExit      = nullptr;
static StateMachTry_t  orig_StateTryEnter       = nullptr;
static StateMachOp_t   orig_StateForceEnter     = nullptr;
static CanEnterState_t orig_WeaponShootCanEnter = nullptr;
static CanEnterState_t orig_PedStateCanEnter    = nullptr;

static void hook_CharActorUpdate(void* self, const MethodInfo* m)    { if (orig_CharActorUpdate) orig_CharActorUpdate(self, m); }
static void hook_CharActorPostSim(void* self, const MethodInfo* m)   { if (orig_CharActorPostSim) orig_CharActorPostSim(self, m); }
static void hook_CharActorPreSim(void* self, const MethodInfo* m)    { if (orig_CharActorPreSim) orig_CharActorPreSim(self, m); }
static bool hook_CharIsStable(void* self, const MethodInfo* m) {
    if (F.skyWalk.load(std::memory_order_relaxed)) return true;
    return orig_CharIsStable ? orig_CharIsStable(self, m) : true;
}
static bool hook_CharIsGrounded(void* self, const MethodInfo* m) {
    if (F.skyWalk.load(std::memory_order_relaxed) || F.walkOnAir.load(std::memory_order_relaxed)) return true;
    return orig_CharIsGrounded ? orig_CharIsGrounded(self, m) : true;
}
static void hook_CharForceNotGround(void* self, const MethodInfo* m) {
    if (F.skyWalk.load(std::memory_order_relaxed) || F.walkOnAir.load(std::memory_order_relaxed)) return;
    if (orig_CharForceNotGround) orig_CharForceNotGround(self, m);
}
static void hook_CharActorLateUpdate(void* self, const MethodInfo* m) {
    if (orig_CharActorLateUpdate) orig_CharActorLateUpdate(self, m);
}
static float hook_KnockoutFallDamage(void* self, float vel, const MethodInfo* m) {
    if (F.godMode.load(std::memory_order_relaxed) ||
        F.noFallDamage.load(std::memory_order_relaxed) ||
        F.skyWalk.load(std::memory_order_relaxed)) {
        return 0.f;
    }
    return orig_KnockoutFallDamage ? orig_KnockoutFallDamage(self, vel, m) : 0.f;
}
static bool hook_FallStateCanEnter(void* self, void* prev, const MethodInfo* m) {
    if (F.skyWalk.load(std::memory_order_relaxed) || F.noFallDamage.load(std::memory_order_relaxed)) return false;
    return orig_FallStateCanEnter ? orig_FallStateCanEnter(self, prev, m) : false;
}
static void hook_StateForceExit(void* self, void* st, const MethodInfo* m) {
    if (orig_StateForceExit) orig_StateForceExit(self, st, m);
}
static bool hook_StateTryEnter(void* self, void* st, const MethodInfo* m) {
    return orig_StateTryEnter ? orig_StateTryEnter(self, st, m) : false;
}
static void hook_StateForceEnter(void* self, void* st, const MethodInfo* m) {
    if (orig_StateForceEnter) orig_StateForceEnter(self, st, m);
}
static bool hook_WeaponShootCanEnter(void* self, void* prev, const MethodInfo* m) {
    if (F.skyWalk.load(std::memory_order_relaxed)) return true;
    return orig_WeaponShootCanEnter ? orig_WeaponShootCanEnter(self, prev, m) : false;
}
static bool hook_PedStateCanEnter(void* self, void* prev, const MethodInfo* m) {
    return orig_PedStateCanEnter ? orig_PedStateCanEnter(self, prev, m) : false;
}

using SliderSetVal_t   = void (*)(void*, float, const MethodInfo*);
using ApplyFallDmg_t   = void (*)(void*, float, const MethodInfo*);
using TakeDamage_t     = void (*)(void*, float, const MethodInfo*);

static SystemUpdate_t orig_ElemHealthSync  = nullptr;
static SystemUpdate_t orig_HudHealthView   = nullptr;
static SliderSetVal_t orig_SliderSetVal    = nullptr;
static SliderSetVal_t orig_SliderSetSilent = nullptr;
static ApplyFallDmg_t orig_ApplyLocalFall  = nullptr;
static TakeDamage_t   orig_TakeDamage      = nullptr;

static void hook_ElemHealthSync(void* self, float dt, const MethodInfo* m) {
    if (orig_ElemHealthSync) orig_ElemHealthSync(self, dt, m);
}
static void hook_HudHealthView(void* self, float dt, const MethodInfo* m) {
    if (orig_HudHealthView) orig_HudHealthView(self, dt, m);
}
static void hook_SliderSetVal(void* self, float v, const MethodInfo* m) {
    if (orig_SliderSetVal) orig_SliderSetVal(self, v, m);
}
static void hook_SliderSetSilent(void* self, float v, const MethodInfo* m) {
    if (orig_SliderSetSilent) orig_SliderSetSilent(self, v, m);
}
static void hook_ApplyLocalFall(void* self, float dmg, const MethodInfo* m) {
    if (F.godMode.load(std::memory_order_relaxed) ||
        F.noFallDamage.load(std::memory_order_relaxed) ||
        F.skyWalk.load(std::memory_order_relaxed)) {
        return;
    }
    if (orig_ApplyLocalFall) orig_ApplyLocalFall(self, dmg, m);
}
static void hook_TakeDamage(void* self, float amount, const MethodInfo* m) {
    if (F.godMode.load(std::memory_order_relaxed)) return;
    if (orig_TakeDamage) orig_TakeDamage(self, amount, m);
}

static SystemUpdate_t orig_IntegrityOnUpdate = nullptr;
static void hook_IntegrityOnUpdate(void* self, float dt, const MethodInfo* m) {
    if (orig_IntegrityOnUpdate) orig_IntegrityOnUpdate(self, dt, m);
}

static SystemUpdate_t orig_TelemetryInstallUpdate = nullptr;
static SystemUpdate_t orig_TelemetryLaunchUpdate = nullptr;

static void hook_TelemetryInstallUpdate(void* self, float dt, const MethodInfo* m) {
    if (orig_TelemetryInstallUpdate) orig_TelemetryInstallUpdate(self, dt, m);
}
static void hook_TelemetryLaunchUpdate(void* self, float dt, const MethodInfo* m) {
    if (orig_TelemetryLaunchUpdate) orig_TelemetryLaunchUpdate(self, dt, m);
}

// ============================================================
// HELPER FUNCTIONS
// ============================================================
static bool safeHook(Il2CppClass* klass, const char* methodName, int args,
                     void* replaceFn, void** outOrig,
                     uintptr_t libBase, uintptr_t libEnd, const char* label) {
    F.hooksTotal.fetch_add(1, std::memory_order_relaxed);
    if (!klass || !methodName || !replaceFn || !outOrig || !il2cpp.class_get_method) {
        return false;
    }

    const Il2CppMethod* m = nullptr;
    GUARDED_RUN(label, {
        m = il2cpp.class_get_method(klass, methodName, args);
    });
    if (!m) {
        LOGI("[hook] %s: '%s'(%d) not found", label, methodName, args);
        return false;
    }

    void* ptr = Il2CppApi::methodPointer(m);
    if (!ptr) {
        LOGE("[hook] %s: '%s' null ptr", label, methodName);
        return false;
    }
    uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < libBase || addr >= libEnd) {
        LOGE("[hook] %s: '%s' %p outside libil2cpp.so", label, methodName, ptr);
        return false;
    }
#if defined(__aarch64__)
    if ((addr & 3u) != 0) {
        LOGE("[hook] %s: unaligned ARM64 addr %p", label, ptr);
        return false;
    }
    const uint32_t* insns = reinterpret_cast<const uint32_t*>(ptr);
    if (insns[0] == 0xd65f03c0u || insns[1] == 0xd65f03c0u || insns[2] == 0xd65f03c0u) {
        LOGI("[hook] %s: '%s' stub <=12B, skipped safely", label, methodName);
        return false;
    }
#endif

#if USE_A64_HOOK
    *outOrig = nullptr;
    GUARDED_RUN(label, {
        A64HookFunction(ptr, replaceFn, outOrig);
    });
    if (*outOrig == nullptr) {
        LOGE("[hook] %s: A64HookFunction('%s') failed", label, methodName);
        return false;
    }
#else
    int rc = -1;
    GUARDED_RUN(label, {
        rc = DobbyHook(ptr, replaceFn, outOrig);
    });
    if (rc != 0) {
        *outOrig = nullptr;
        LOGE("[hook] %s: DobbyHook('%s') failed rc=%d", label, methodName, rc);
        return false;
    }
#endif

    F.hooksInstalled.fetch_add(1, std::memory_order_relaxed);
    LOGI("[hook] %s: hooked '%s' @ %p", label, methodName, ptr);
    return true;
}

static size_t safeFieldOffset(Il2CppClass* klass, const char* fieldName) {
    if (!klass || !fieldName || !il2cpp.class_get_field || !il2cpp.field_get_offset) return 0;
    size_t off = 0;
    GUARDED_RUN(fieldName, {
        if (auto* f = il2cpp.class_get_field(klass, fieldName)) {
            off = il2cpp.field_get_offset(f);
        }
    });
    return off;
}

static bool isSafeModeFilePresent() {
    return access("/sdcard/modmenu_safe.txt", F_OK) == 0 ||
           access("/data/local/tmp/modmenu_safe.txt", F_OK) == 0;
}

static void* waitForIl2Cpp(int timeoutSeconds = 90) {
    const int attempts = timeoutSeconds * 2;
    for (int i = 0; i < attempts; i++) {
        uintptr_t base = 0, end = 0;
        if (KittyMemory::getLibraryRange("libil2cpp.so", base, end)) {
            void* handle = dlopen("libil2cpp.so", RTLD_NOLOAD | RTLD_NOW);
            if (handle) {
                g_libBase.store(base, std::memory_order_relaxed);
                g_libEnd.store(end, std::memory_order_relaxed);
                LOGI("[init] libil2cpp.so mapped 0x%" PRIxPTR "-0x%" PRIxPTR, base, end);
                return handle;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    LOGE("[init] libil2cpp.so timeout after %ds", timeoutSeconds);
    return nullptr;
}

static Il2CppDomain* waitForDomain(int timeoutSeconds = 30) {
    if (!il2cpp.domain_get) return nullptr;
    for (int i = 0; i < timeoutSeconds * 2; i++) {
        Il2CppDomain* d = nullptr;
        GUARDED_RUN("domain_get", { d = il2cpp.domain_get(); });
        if (d) return d;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    return nullptr;
}

static Il2CppClass* findClassSafe(Il2CppDomain* domain, const char* fullName) {
    if (!domain || !fullName) return nullptr;
    Il2CppClass* k = nullptr;
    GUARDED_RUN(fullName, {
        k = il2cpp.findClass(fullName);
    });
    return k;
}

static void installAllHooks(Il2CppDomain* domain, uintptr_t libBase, uintptr_t libEnd) {
    // Device spoof is now optional (toggle in menu)
    // F.deviceSpoof.store(true, std::memory_order_relaxed); 

    if (auto* k = findClassSafe(domain, "UnityEngine.SystemInfo")) {
        safeHook(k, "get_deviceUniqueIdentifier", 0, (void*)hook_GetDeviceUniqueId, (void**)&orig_GetDeviceUniqueId, libBase, libEnd, "SystemInfo.DeviceId");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.SettingsFeature.Systems.SettingsServiceSystem")) {
        safeHook(k, "GetDeviceId", 0, (void*)hook_SettingsGetDeviceId, (void**)&orig_SettingsGetDevId, libBase, libEnd, "Settings.GetDeviceId");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.WeaponFeature.Systems.WeaponProduceAttackRangedSystem")) {
        safeHook(k, "RayCastAttackRanged", 7, (void*)hook_RayCast7, (void**)&orig_RayCast7, libBase, libEnd, "RayCastAttackRanged.7");
        safeHook(k, "RayCastAttackRanged", 8, (void*)hook_RayCast8, (void**)&orig_RayCast8, libBase, libEnd, "RayCastAttackRanged.8");
        safeHook(k, "OnUpdate", 1, (void*)hook_WeaponOnUpdate, (void**)&orig_WeaponOnUpdate, libBase, libEnd, "WeaponSystem.OnUpdate");
        safeHook(k, "ProcessHits", 6, (void*)hook_ProcessHits6, (void**)&orig_ProcessHits6, libBase, libEnd, "Weapon.ProcessHits");
        safeHook(k, "GetPenetrationParameters", -1, (void*)hook_WallPenParams, (void**)&orig_WallPenParams, libBase, libEnd, "WallPen.GetPenParams");
        safeHook(k, "TryGetPenetrationDistance", -1, (void*)hook_WallPenDist, (void**)&orig_WallPenDist, libBase, libEnd, "WallPen.TryGetPenDist");
    }
    if (auto* k = findClassSafe(domain, "UnityEngine.Camera")) {
        safeHook(k, "set_fieldOfView", 1, (void*)hook_CameraSetFov, (void**)&orig_CameraSetFov, libBase, libEnd, "Camera.set_fieldOfView");
        safeHook(k, "get_fieldOfView", 0, (void*)hook_CameraGetFov, (void**)&orig_CameraGetFov, libBase, libEnd, "Camera.get_fieldOfView");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.MainCameraFeature.Systems.Universal.UniversalCameraSystem")) {
        safeHook(k, "ApplyInputWithVerticalRotationLimit", 2, (void*)hook_UnivCamRot, (void**)&orig_UnivCamRot, libBase, libEnd, "UniversalCameraSystem");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.MainCameraFeature.Systems.CameraFollowingPedSystem")) {
        safeHook(k, "OnUpdate", 1, (void*)hook_CamFollowPed, (void**)&orig_CamFollowPed, libBase, libEnd, "FreeCam.Ped");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.MainCameraFeature.Systems.CameraFollowingVehicleSystem")) {
        safeHook(k, "OnUpdate", 1, (void*)hook_CamFollowVeh, (void**)&orig_CamFollowVeh, libBase, libEnd, "FreeCam.Veh");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.MainCameraFeature.Systems.CameraPlacementSystem")) {
        safeHook(k, "OnUpdate", 1, (void*)hook_CamPlacement, (void**)&orig_CamPlacement, libBase, libEnd, "FreeCam.Placement");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.SoundFmodFeature.Services.SoundFmodPriorityService")) {
        safeHook(k, "SwitchListener", 1, (void*)hook_SwitchListener, (void**)&orig_SwitchListener, libBase, libEnd, "SoundFmod.SwitchListener");
    }
    if (auto* k = findClassSafe(domain, "Lightbug.CharacterControllerPro.Core.CharacterActor")) {
        safeHook(k, "Update", 0, (void*)hook_CharActorUpdate, (void**)&orig_CharActorUpdate, libBase, libEnd, "SkyWalk.Update");
        safeHook(k, "PostSimulationUpdate", 1, (void*)hook_CharActorPostSim, (void**)&orig_CharActorPostSim, libBase, libEnd, "SkyWalk.PostSim");
        safeHook(k, "PreSimulationUpdate", 1, (void*)hook_CharActorPreSim, (void**)&orig_CharActorPreSim, libBase, libEnd, "SkyWalk.PreSim");
        safeHook(k, "get_IsStable", 0, (void*)hook_CharIsStable, (void**)&orig_CharIsStable, libBase, libEnd, "SkyWalk.IsStable");
        safeHook(k, "get_IsGrounded", 0, (void*)hook_CharIsGrounded, (void**)&orig_CharIsGrounded, libBase, libEnd, "SkyWalk.ActorIsGrounded");
        safeHook(k, "ForceNotGrounded", 0, (void*)hook_CharForceNotGround, (void**)&orig_CharForceNotGround, libBase, libEnd, "SkyWalk.ForceNotGrounded");
        safeHook(k, "LateUpdate", 0, (void*)hook_CharActorLateUpdate, (void**)&orig_CharActorLateUpdate, libBase, libEnd, "CharActor.LateUpdate(head)");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.PedViewFeature.DataContainers.PedKnockoutParameters")) {
        if (!safeHook(k, "GetFallDamage", 1, (void*)hook_KnockoutFallDamage, (void**)&orig_KnockoutFallDamage, libBase, libEnd, "SkyWalk.FallDamage")) {
            safeHook(k, "CalculateFallDamage", 1, (void*)hook_KnockoutFallDamage, (void**)&orig_KnockoutFallDamage, libBase, libEnd, "SkyWalk.FallDamage");
        }
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.PedViewFeature.StateMachine.States.Fall.FallState")) {
        safeHook(k, "CanEnterState", 1, (void*)hook_FallStateCanEnter, (void**)&orig_FallStateCanEnter, libBase, libEnd, "SkyWalk.FallState");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.PedViewFeature.StateMachine.PedStateMachine")) {
        safeHook(k, "ForceExit", 1, (void*)hook_StateForceExit, (void**)&orig_StateForceExit, libBase, libEnd, "SkyWalk.ForceExit");
        safeHook(k, "TryEnter", 1, (void*)hook_StateTryEnter, (void**)&orig_StateTryEnter, libBase, libEnd, "SkyWalk.TryEnter");
        safeHook(k, "ForceEnter", 1, (void*)hook_StateForceEnter, (void**)&orig_StateForceEnter, libBase, libEnd, "GodMode.ForceEnter");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.PedViewFeature.StateMachine.States.Weapon.WeaponRangeShootState")) {
        safeHook(k, "CanEnterState", 1, (void*)hook_WeaponShootCanEnter, (void**)&orig_WeaponShootCanEnter, libBase, libEnd, "SkyWalk.WeaponShoot");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.PedViewFeature.StateMachine.PedState")) {
        safeHook(k, "CanEnterState", 1, (void*)hook_PedStateCanEnter, (void**)&orig_PedStateCanEnter, libBase, libEnd, "SkyWalk.PedState");
    }
    if (auto* k = findClassSafe(domain, "dev.Scripts.ECS.Morpeh.Features.ElementsFeature.Systems.ElementHealthSyncSystem")) {
        safeHook(k, "OnUpdate", 1, (void*)hook_ElemHealthSync, (void**)&orig_ElemHealthSync, libBase, libEnd, "ElementHealthSync.OnUpdate");
    } else if (auto* k2 = findClassSafe(domain, "ElementHealthSyncSystem")) {
        safeHook(k2, "OnUpdate", 1, (void*)hook_ElemHealthSync, (void**)&orig_ElemHealthSync, libBase, libEnd, "ElementHealthSync.OnUpdate");
    }
    if (auto* k = findClassSafe(domain, "UpdateHudHealthViewSystem")) {
        safeHook(k, "OnUpdate", 1, (void*)hook_HudHealthView, (void**)&orig_HudHealthView, libBase, libEnd, "HudHealthView.OnUpdate");
    }
    if (auto* k = findClassSafe(domain, "UnityEngine.UI.Slider")) {
        safeHook(k, "set_value", 1, (void*)hook_SliderSetVal, (void**)&orig_SliderSetVal, libBase, libEnd, "Slider.set_value");
        safeHook(k, "SetValueWithoutNotify", 1, (void*)hook_SliderSetSilent, (void**)&orig_SliderSetSilent, libBase, libEnd, "Slider.SetSilent");
    }
    if (auto* k = findClassSafe(domain, "PedViewKnockoutService")) {
        safeHook(k, "ApplyLocalFallDamage", 1, (void*)hook_ApplyLocalFall, (void**)&orig_ApplyLocalFall, libBase, libEnd, "FallDamage.Apply");
    }
    if (auto* k = findClassSafe(domain, "Lightbug.CharacterControllerPro.Core.PhysicsActor")) {
        safeHook(k, "Update", 0, (void*)hook_CharActorUpdate, (void**)&orig_CharActorUpdate, libBase, libEnd, "PhysicsActor.Update");
        safeHook(k, "FixedUpdate", 0, (void*)hook_CharActorLateUpdate, (void**)&orig_CharActorLateUpdate, libBase, libEnd, "PhysicsActor.FixedUpdate");
    }
    
    // Safety hooks
    if (auto* k = findClassSafe(domain, "CheckIntegrityServerProofSystem")) {
        safeHook(k, "OnUpdate", 1, (void*)hook_IntegrityOnUpdate, (void**)&orig_IntegrityOnUpdate, libBase, libEnd, "Integrity.OnUpdate");
    }
    if (auto* k = findClassSafe(domain, "TelemetryInstallInfoSystem")) {
        safeHook(k, "OnUpdate", 1, (void*)hook_TelemetryInstallUpdate, (void**)&orig_TelemetryInstallUpdate, libBase, libEnd, "Telemetry.Install.OnUpdate");
    }
    if (auto* k = findClassSafe(domain, "TelemetryLaunchInfoSystem")) {
        safeHook(k, "OnUpdate", 1, (void*)hook_TelemetryLaunchUpdate, (void**)&orig_TelemetryLaunchUpdate, libBase, libEnd, "Telemetry.Launch.OnUpdate");
    }
}

static bool installHooksSafely() {
    void* handle = waitForIl2Cpp();
    if (!handle) return false;

    std::this_thread::sleep_for(std::chrono::milliseconds(100)); 

    if (!il2cpp.init(handle)) {
        LOGE("[init] il2cpp.init FAILED");
        return false;
    }

    Il2CppDomain* domain = waitForDomain();
    if (!domain) return false;

    if (il2cpp.thread_attach) {
        GUARDED_RUN("thread_attach", { il2cpp.thread_attach(domain); });
    }

    for (int i = 0; i < 20; i++) {
        if (findClassSafe(domain, "Lightbug.CharacterControllerPro.Core.PhysicsActor")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    uintptr_t base = g_libBase.load(std::memory_order_relaxed);
    uintptr_t end  = g_libEnd.load(std::memory_order_relaxed);
    installAllHooks(domain, base, end);

    F.hooked.store(true, std::memory_order_relaxed);
    return true;
}

static void hackThread() {
    LOGI("[init] background thread started (pid=%d)", getpid());
    installHooksSafely();
    while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
}

// ============================================================
// JNI BRIDGE
// ============================================================
#define JNI_FN(name) Java_com_bonika_modmenu_NativeBridge_##name
extern "C" {
JNIEXPORT void JNICALL JNI_FN(setEspEnabled)(JNIEnv*, jclass, jboolean v)           { F.esp = v; }
JNIEXPORT void JNICALL JNI_FN(setEspDistance)(JNIEnv*, jclass, jfloat v)            { F.espDistance = v; }
JNIEXPORT void JNICALL JNI_FN(setSkeletonEsp)(JNIEnv*, jclass, jboolean v)          { F.skeleton = v; }
JNIEXPORT void JNICALL JNI_FN(setShowNpcs)(JNIEnv*, jclass, jboolean v)             { F.showNpcs = v; }
JNIEXPORT void JNICALL JNI_FN(setShowVehicles)(JNIEnv*, jclass, jboolean v)         { F.showVehicles = v; }
JNIEXPORT void JNICALL JNI_FN(setEspBoxColor)(JNIEnv*, jclass, jint v)              { F.espBoxColor = v; }
JNIEXPORT void JNICALL JNI_FN(setGodMode)(JNIEnv*, jclass, jboolean v)              { F.godMode = v; }
JNIEXPORT void JNICALL JNI_FN(setInfiniteAmmo)(JNIEnv*, jclass, jboolean v)         { F.infiniteAmmo = v; }
JNIEXPORT void JNICALL JNI_FN(setRapidFire)(JNIEnv*, jclass, jboolean v)            { F.rapidFire = v; }
JNIEXPORT void JNICALL JNI_FN(setNoRecoil)(JNIEnv*, jclass, jboolean v)             { F.noRecoil = v; }
JNIEXPORT void JNICALL JNI_FN(setSilentAim)(JNIEnv*, jclass, jboolean v)            { F.silentAim = v; }
JNIEXPORT void JNICALL JNI_FN(setBulletWallhack)(JNIEnv*, jclass, jboolean v)       { F.bulletWallhack = v; }
JNIEXPORT void JNICALL JNI_FN(setNoFallDamage)(JNIEnv*, jclass, jboolean v)         { F.noFallDamage = v; }
JNIEXPORT void JNICALL JNI_FN(setVehicleSpeedEnabled)(JNIEnv*, jclass, jboolean v)  { F.vehicleSpeedOn = v; }
JNIEXPORT void JNICALL JNI_FN(setVehicleSpeedMultiplier)(JNIEnv*, jclass, jfloat v) { F.vehicleSpeed = v; }
JNIEXPORT void JNICALL JNI_FN(setPlayerSpeedEnabled)(JNIEnv*, jclass, jboolean v)   { F.playerSpeedOn = v; }
JNIEXPORT void JNICALL JNI_FN(setPlayerSpeedMultiplier)(JNIEnv*, jclass, jfloat v)  { F.playerSpeed = v; }
JNIEXPORT void JNICALL JNI_FN(setSkyWalk)(JNIEnv*, jclass, jboolean v)              { F.skyWalk = v; }
JNIEXPORT void JNICALL JNI_FN(setWalkOnAir)(JNIEnv*, jclass, jboolean v)            { F.walkOnAir = v; }
JNIEXPORT void JNICALL JNI_FN(setAutoWalk)(JNIEnv*, jclass, jboolean v)             { F.autoWalk = v; }
JNIEXPORT void JNICALL JNI_FN(setInfiniteStamina)(JNIEnv*, jclass, jboolean v)      { F.infiniteStamina = v; }
JNIEXPORT void JNICALL JNI_FN(teleportToWaypoint)(JNIEnv*, jclass)                  { F.teleportRequested = true; }
JNIEXPORT void JNICALL JNI_FN(setInstantBrake)(JNIEnv*, jclass, jboolean v)         { F.instantBrake = v; }
JNIEXPORT void JNICALL JNI_FN(setFov)(JNIEnv*, jclass, jfloat v)                   { F.fov = v; }
JNIEXPORT void JNICALL JNI_FN(setFovOverride)(JNIEnv*, jclass, jboolean v)          { F.fovOverride = v; }
JNIEXPORT void JNICALL JNI_FN(setNightVision)(JNIEnv*, jclass, jboolean v)          { F.nightVision = v; }
JNIEXPORT void JNICALL JNI_FN(setFreeFly)(JNIEnv*, jclass, jboolean v)              { F.freeFly = v; }
JNIEXPORT void JNICALL JNI_FN(setFreeCam)(JNIEnv*, jclass, jboolean v)              { F.freeCam = v; }
JNIEXPORT void JNICALL JNI_FN(setExtendedRange)(JNIEnv*, jclass, jboolean v)        { F.extendedRange = v; }
JNIEXPORT void JNICALL JNI_FN(setHeadEnlarge)(JNIEnv*, jclass, jboolean v)          { F.headEnlarge = v; }
JNIEXPORT void JNICALL JNI_FN(setHeadScale)(JNIEnv*, jclass, jfloat v)              { F.headScale = v; }
JNIEXPORT void JNICALL JNI_FN(setDeviceSpoof)(JNIEnv*, jclass, jboolean v)          { F.deviceSpoof = v; }
JNIEXPORT void JNICALL JNI_FN(regenerateSpoofId)(JNIEnv*, jclass) {
    F.spoofSeed.fetch_add(0x9E3779B9u, std::memory_order_relaxed);
    refreshSpoofHex(F.spoofSeed.load(std::memory_order_relaxed));
}
JNIEXPORT jboolean JNICALL JNI_FN(isHooked)(JNIEnv*, jclass)           { return F.hooked.load(); }
JNIEXPORT jint JNICALL JNI_FN(getHooksInstalled)(JNIEnv*, jclass)      { return F.hooksInstalled.load(); }
JNIEXPORT jint JNICALL JNI_FN(getHooksTotal)(JNIEnv*, jclass)          { return F.hooksTotal.load(); }
JNIEXPORT jint JNICALL JNI_FN(getFaultsRecovered)(JNIEnv*, jclass)     { return F.faultsRecovered.load(); }
JNIEXPORT jfloatArray JNICALL JNI_FN(getPlayerPosition)(JNIEnv* env, jclass) {
    if (!env) return nullptr;
    jfloatArray a = env->NewFloatArray(3);
    if (!a) return nullptr;
    float xyz[3] = {F.playerPos.x, F.playerPos.y, F.playerPos.z};
    env->SetFloatArrayRegion(a, 0, 3, xyz);
    return a;
}
JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM*, void*) {
    bool expected = false;
    if (g_initStarted.compare_exchange_strong(expected, true)) {
        try { std::thread(hackThread).detach(); } catch (...) { g_initStarted = false; }
    }
    return JNI_VERSION_1_6;
}
} // extern "C"
