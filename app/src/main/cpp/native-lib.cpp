// ============================================================
// native-lib.cpp - Pure Anti-Cheat Bypass (No Extra Hooks)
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

static std::atomic<uintptr_t> g_libBase{0};
static std::atomic<uintptr_t> g_libEnd{0};
static std::atomic<bool> g_initStarted{false};

// ============================================================
// HOOK DEFINITIONS (INTEGRITY & TELEMETRY ONLY)
// ============================================================
using SystemUpdate_t = void (*)(void*, float, const MethodInfo*);
using BoolReturn_t   = bool (*)(void*, const MethodInfo*);
using SignReturn_t   = void* (*)(void*, void*, const MethodInfo*);

// Integrity
static SystemUpdate_t orig_IntegrityOnUpdate = nullptr;
static BoolReturn_t   orig_IntegrityIsEnabled = nullptr;
static SignReturn_t   orig_Sign = nullptr;

// Telemetry
static SystemUpdate_t orig_TelemetryInstallUpdate = nullptr;
static BoolReturn_t   orig_TelemetryInstallEnabled = nullptr;
static SystemUpdate_t orig_TelemetryLaunchUpdate = nullptr;
static BoolReturn_t   orig_TelemetryLaunchEnabled = nullptr;

static bool hook_IntegrityIsEnabled(void* self, const MethodInfo* m) {
    LOGI("[Bypass] CheckIntegrityServerProofSystem.IsEnabled -> FALSE");
    return false;
}

static void hook_IntegrityOnUpdate(void* self, float dt, const MethodInfo* m) {
    if (orig_IntegrityOnUpdate) orig_IntegrityOnUpdate(self, dt, m);
}

static void* hook_Sign(void* self, void* data, const MethodInfo* m) {
    return orig_Sign ? orig_Sign(self, data, m) : nullptr;
}

static bool hook_TelemetryInstallEnabled(void* self, const MethodInfo* m) {
    LOGI("[Bypass] TelemetryInstallInfoSystem.IsEnabled -> FALSE");
    return false;
}

static void hook_TelemetryInstallUpdate(void* self, float dt, const MethodInfo* m) {
    if (orig_TelemetryInstallUpdate) orig_TelemetryInstallUpdate(self, dt, m);
}

static bool hook_TelemetryLaunchEnabled(void* self, const MethodInfo* m) {
    LOGI("[Bypass] TelemetryLaunchInfoSystem.IsEnabled -> FALSE");
    return false;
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
    if (!klass || !methodName || !replaceFn || !outOrig || !il2cpp.class_get_method) return false;

    const Il2CppMethod* m = nullptr;
    GUARDED_RUN(label, { m = il2cpp.class_get_method(klass, methodName, args); });
    if (!m) {
        LOGI("[hook] %s: '%s'(%d) not found", label, methodName, args);
        return false;
    }

    void* ptr = Il2CppApi::methodPointer(m);
    if (!ptr) return false;
    uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < libBase || addr >= libEnd) return false;
#if defined(__aarch64__)
    if ((addr & 3u) != 0) return false;
    const uint32_t* insns = reinterpret_cast<const uint32_t*>(ptr);
    bool allowStub = (strstr(label, "IsEnabled") != nullptr) || (strstr(label, "Telemetry") != nullptr) || (strstr(label, "Integrity") != nullptr);
    if (!allowStub && (insns[0] == 0xd65f03c0u || insns[1] == 0xd65f03c0u || insns[2] == 0xd65f03c0u)) {
        return false;
    }
#endif

#if USE_A64_HOOK
    *outOrig = nullptr;
    GUARDED_RUN(label, { A64HookFunction(ptr, replaceFn, outOrig); });
    if (*outOrig == nullptr) return false;
#else
    int rc = -1;
    GUARDED_RUN(label, { rc = DobbyHook(ptr, replaceFn, outOrig); });
    if (rc != 0) return false;
#endif

    F.hooksInstalled.fetch_add(1, std::memory_order_relaxed);
    LOGI("[hook] %s: hooked '%s'", label, methodName);
    return true;
}

static void* waitForIl2Cpp(int timeoutSeconds = 90) {
    for (int i = 0; i < timeoutSeconds * 2; i++) {
        uintptr_t base = 0, end = 0;
        if (KittyMemory::getLibraryRange("libil2cpp.so", base, end)) {
            void* handle = dlopen("libil2cpp.so", RTLD_NOLOAD | RTLD_NOW);
            if (handle) {
                g_libBase.store(base, std::memory_order_relaxed);
                g_libEnd.store(end, std::memory_order_relaxed);
                return handle;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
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
    GUARDED_RUN(fullName, { k = il2cpp.findClass(fullName); });
    return k;
}

// ============================================================
// INSTALL HOOKS (ONLY BYPASS)
// ============================================================
static void installAllHooks(Il2CppDomain* domain, uintptr_t libBase, uintptr_t libEnd) {
    // 1. Integrity Bypass
    if (auto* k = findClassSafe(domain, "CheckIntegrityServerProofSystem")) {
        safeHook(k, "IsEnabled", 0, (void*)hook_IntegrityIsEnabled, (void**)&orig_IntegrityIsEnabled, libBase, libEnd, "Integrity.IsEnabled");
        safeHook(k, "OnUpdate", 1, (void*)hook_IntegrityOnUpdate, (void**)&orig_IntegrityOnUpdate, libBase, libEnd, "Integrity.OnUpdate");
    }
    if (auto* k = findClassSafe(domain, "CheckIntegrityDeviceKeyService")) {
        safeHook(k, "Sign", 1, (void*)hook_Sign, (void**)&orig_Sign, libBase, libEnd, "Integrity.Sign");
    }

    // 2. Telemetry Bypass (Hide Mod Library)
    if (auto* k = findClassSafe(domain, "TelemetryInstallInfoSystem")) {
        safeHook(k, "IsEnabled", 0, (void*)hook_TelemetryInstallEnabled, (void**)&orig_TelemetryInstallEnabled, libBase, libEnd, "Telemetry.Install.IsEnabled");
        safeHook(k, "OnUpdate", 1, (void*)hook_TelemetryInstallUpdate, (void**)&orig_TelemetryInstallUpdate, libBase, libEnd, "Telemetry.Install.OnUpdate");
    }
    if (auto* k = findClassSafe(domain, "TelemetryLaunchInfoSystem")) {
        safeHook(k, "IsEnabled", 0, (void*)hook_TelemetryLaunchEnabled, (void**)&orig_TelemetryLaunchEnabled, libBase, libEnd, "Telemetry.Launch.IsEnabled");
        safeHook(k, "OnUpdate", 1, (void*)hook_TelemetryLaunchUpdate, (void**)&orig_TelemetryLaunchUpdate, libBase, libEnd, "Telemetry.Launch.OnUpdate");
    }
}

static bool installHooksSafely() {
    void* handle = waitForIl2Cpp();
    if (!handle) return false;

    std::this_thread::sleep_for(std::chrono::milliseconds(100)); 

    if (!il2cpp.init(handle)) return false;

    Il2CppDomain* domain = waitForDomain();
    if (!domain) return false;

    if (il2cpp.thread_attach) {
        GUARDED_RUN("thread_attach", { il2cpp.thread_attach(domain); });
    }

    for (int i = 0; i < 20; i++) {
        if (findClassSafe(domain, "CheckIntegrityServerProofSystem")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    uintptr_t base = g_libBase.load(std::memory_order_relaxed);
    uintptr_t end  = g_libEnd.load(std::memory_order_relaxed);
    installAllHooks(domain, base, end);

    F.hooked.store(true, std::memory_order_relaxed);
    return true;
}

static void hackThread() {
    installHooksSafely();
    while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
}

// ============================================================
// JNI BRIDGE (STUBS TO PREVENT JAVA CRASHES)
// ============================================================
#define JNI_FN(name) Java_com_bonika_modmenu_NativeBridge_##name
extern "C" {
JNIEXPORT void JNICALL JNI_FN(setEspEnabled)(JNIEnv*, jclass, jboolean v)           {}
JNIEXPORT void JNICALL JNI_FN(setEspDistance)(JNIEnv*, jclass, jfloat v)            {}
JNIEXPORT void JNICALL JNI_FN(setSkeletonEsp)(JNIEnv*, jclass, jboolean v)          {}
JNIEXPORT void JNICALL JNI_FN(setShowNpcs)(JNIEnv*, jclass, jboolean v)             {}
JNIEXPORT void JNICALL JNI_FN(setShowVehicles)(JNIEnv*, jclass, jboolean v)         {}
JNIEXPORT void JNICALL JNI_FN(setEspBoxColor)(JNIEnv*, jclass, jint v)              {}
JNIEXPORT void JNICALL JNI_FN(setGodMode)(JNIEnv*, jclass, jboolean v)              {}
JNIEXPORT void JNICALL JNI_FN(setInfiniteAmmo)(JNIEnv*, jclass, jboolean v)         {}
JNIEXPORT void JNICALL JNI_FN(setRapidFire)(JNIEnv*, jclass, jboolean v)            {}
JNIEXPORT void JNICALL JNI_FN(setNoRecoil)(JNIEnv*, jclass, jboolean v)             {}
JNIEXPORT void JNICALL JNI_FN(setSilentAim)(JNIEnv*, jclass, jboolean v)            {}
JNIEXPORT void JNICALL JNI_FN(setBulletWallhack)(JNIEnv*, jclass, jboolean v)       {}
JNIEXPORT void JNICALL JNI_FN(setNoFallDamage)(JNIEnv*, jclass, jboolean v)         {}
JNIEXPORT void JNICALL JNI_FN(setVehicleSpeedEnabled)(JNIEnv*, jclass, jboolean v)  {}
JNIEXPORT void JNICALL JNI_FN(setVehicleSpeedMultiplier)(JNIEnv*, jclass, jfloat v) {}
JNIEXPORT void JNICALL JNI_FN(setPlayerSpeedEnabled)(JNIEnv*, jclass, jboolean v)   {}
JNIEXPORT void JNICALL JNI_FN(setPlayerSpeedMultiplier)(JNIEnv*, jclass, jfloat v)  {}
JNIEXPORT void JNICALL JNI_FN(setSkyWalk)(JNIEnv*, jclass, jboolean v)              {}
JNIEXPORT void JNICALL JNI_FN(setWalkOnAir)(JNIEnv*, jclass, jboolean v)            {}
JNIEXPORT void JNICALL JNI_FN(setAutoWalk)(JNIEnv*, jclass, jboolean v)             {}
JNIEXPORT void JNICALL JNI_FN(setInfiniteStamina)(JNIEnv*, jclass, jboolean v)      {}
JNIEXPORT void JNICALL JNI_FN(teleportToWaypoint)(JNIEnv*, jclass)                  {}
JNIEXPORT void JNICALL JNI_FN(setInstantBrake)(JNIEnv*, jclass, jboolean v)         {}
JNIEXPORT void JNICALL JNI_FN(setFov)(JNIEnv*, jclass, jfloat v)                   {}
JNIEXPORT void JNICALL JNI_FN(setFovOverride)(JNIEnv*, jclass, jboolean v)          {}
JNIEXPORT void JNICALL JNI_FN(setNightVision)(JNIEnv*, jclass, jboolean v)          {}
JNIEXPORT void JNICALL JNI_FN(setFreeFly)(JNIEnv*, jclass, jboolean v)              {}
JNIEXPORT void JNICALL JNI_FN(setFreeCam)(JNIEnv*, jclass, jboolean v)              {}
JNIEXPORT void JNICALL JNI_FN(setExtendedRange)(JNIEnv*, jclass, jboolean v)        {}
JNIEXPORT void JNICALL JNI_FN(setHeadEnlarge)(JNIEnv*, jclass, jboolean v)          {}
JNIEXPORT void JNICALL JNI_FN(setHeadScale)(JNIEnv*, jclass, jfloat v)              {}
JNIEXPORT void JNICALL JNI_FN(setDeviceSpoof)(JNIEnv*, jclass, jboolean v)          {}
JNIEXPORT void JNICALL JNI_FN(regenerateSpoofId)(JNIEnv*, jclass)                   {}

JNIEXPORT jboolean JNICALL JNI_FN(isHooked)(JNIEnv*, jclass)           { return F.hooked.load(); }
JNIEXPORT jint JNICALL JNI_FN(getHooksInstalled)(JNIEnv*, jclass)      { return F.hooksInstalled.load(); }
JNIEXPORT jint JNICALL JNI_FN(getHooksTotal)(JNIEnv*, jclass)          { return F.hooksTotal.load(); }
JNIEXPORT jint JNICALL JNI_FN(getFaultsRecovered)(JNIEnv*, jclass)     { return F.faultsRecovered.load(); }
JNIEXPORT jfloatArray JNICALL JNI_FN(getPlayerPosition)(JNIEnv* env, jclass) {
    if (!env) return nullptr;
    jfloatArray a = env->NewFloatArray(3);
    if (!a) return nullptr;
    float xyz[3] = {0,0,0};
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
