// ============================================================
// native-lib.cpp - Pure Anti-Cheat Bypass (No Dobby, Safe Patch)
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
// MEMORY PATCH ENGINE (SAFE, NO DOBBY)
// ============================================================
static bool patchMethod(Il2CppClass* klass, const char* methodName, int args,
                        const uint32_t* instructions, int count,
                        uintptr_t libBase, uintptr_t libEnd, const char* label) {
    F.hooksTotal.fetch_add(1, std::memory_order_relaxed);
    if (!klass || !methodName || !instructions || count <= 0) return false;

    const Il2CppMethod* m = nullptr;
    GUARDED_RUN(label, { m = il2cpp.class_get_method(klass, methodName, args); });
    if (!m) {
        LOGI("[patch] %s: '%s' not found", label, methodName);
        return false;
    }

    void* ptr = Il2CppApi::methodPointer(m);
    if (!ptr) return false;

    uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < libBase || addr >= libEnd) return false;

    // Check if already patched
    const uint32_t* existing = reinterpret_cast<const uint32_t*>(ptr);
    if (existing[0] == instructions[0] && existing[1] == instructions[1]) {
        LOGI("[patch] %s: already patched", label);
        F.hooksInstalled.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    size_t size = count * 4;
    void* patchData = const_cast<uint32_t*>(instructions);
    if (KittyMemory::memWrite(ptr, patchData, size)) {
        LOGI("[patch] %s: patched successfully at %p", label, ptr);
        F.hooksInstalled.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    LOGE("[patch] %s: memWrite failed", label);
    return false;
}

// ============================================================
// HELPER FUNCTIONS
// ============================================================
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
// PATCH FUNCTIONS
// ============================================================
// mov w0, #0; ret
static const uint32_t PATCH_RETURN_FALSE[] = {0x52800000u, 0xd65f03c0u};

static void applyPatches(Il2CppDomain* domain, uintptr_t libBase, uintptr_t libEnd) {
    // 1. CheckIntegrityServerProofSystem.IsEnabled -> return false
    if (auto* k = findClassSafe(domain, "CheckIntegrityServerProofSystem")) {
        patchMethod(k, "IsEnabled", 0, PATCH_RETURN_FALSE, 2, libBase, libEnd, "Integrity.IsEnabled");
    }

    // 2. TelemetryInstallInfoSystem.IsEnabled -> return false
    if (auto* k = findClassSafe(domain, "TelemetryInstallInfoSystem")) {
        patchMethod(k, "IsEnabled", 0, PATCH_RETURN_FALSE, 2, libBase, libEnd, "Telemetry.Install.IsEnabled");
    }

    // 3. TelemetryLaunchInfoSystem.IsEnabled -> return false
    if (auto* k = findClassSafe(domain, "TelemetryLaunchInfoSystem")) {
        patchMethod(k, "IsEnabled", 0, PATCH_RETURN_FALSE, 2, libBase, libEnd, "Telemetry.Launch.IsEnabled");
    }
}

static bool installPatchesSafely() {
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

    // Wait for classes to be loaded
    for (int i = 0; i < 30; i++) {
        if (findClassSafe(domain, "CheckIntegrityServerProofSystem")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    uintptr_t base = g_libBase.load(std::memory_order_relaxed);
    uintptr_t end  = g_libEnd.load(std::memory_order_relaxed);

    applyPatches(domain, base, end);

    F.hooked.store(true, std::memory_order_relaxed);
    LOGI("[init] Patches installed: %d / %d (faults=%d)",
         F.hooksInstalled.load(), F.hooksTotal.load(), F.faultsRecovered.load());
    return true;
}

static void hackThread() {
    LOGI("[init] background thread started (pid=%d)", getpid());
    installPatchesSafely();
    while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
}

// ============================================================
// JNI BRIDGE (STUBS - NO OPS)
// ============================================================
#define JNI_FN(name) Java_com_bonika_modmenu_NativeBridge_##name
extern "C" {
JNIEXPORT void JNICALL JNI_FN(setEspEnabled)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setEspDistance)(JNIEnv*, jclass, jfloat) {}
JNIEXPORT void JNICALL JNI_FN(setSkeletonEsp)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setShowNpcs)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setShowVehicles)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setEspBoxColor)(JNIEnv*, jclass, jint) {}
JNIEXPORT void JNICALL JNI_FN(setGodMode)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setInfiniteAmmo)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setRapidFire)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setNoRecoil)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setSilentAim)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setBulletWallhack)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setNoFallDamage)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setVehicleSpeedEnabled)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setVehicleSpeedMultiplier)(JNIEnv*, jclass, jfloat) {}
JNIEXPORT void JNICALL JNI_FN(setPlayerSpeedEnabled)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setPlayerSpeedMultiplier)(JNIEnv*, jclass, jfloat) {}
JNIEXPORT void JNICALL JNI_FN(setSkyWalk)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setWalkOnAir)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setAutoWalk)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setInfiniteStamina)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(teleportToWaypoint)(JNIEnv*, jclass) {}
JNIEXPORT void JNICALL JNI_FN(setInstantBrake)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setFov)(JNIEnv*, jclass, jfloat) {}
JNIEXPORT void JNICALL JNI_FN(setFovOverride)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setNightVision)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setFreeFly)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setFreeCam)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setExtendedRange)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setHeadEnlarge)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(setHeadScale)(JNIEnv*, jclass, jfloat) {}
JNIEXPORT void JNICALL JNI_FN(setDeviceSpoof)(JNIEnv*, jclass, jboolean) {}
JNIEXPORT void JNICALL JNI_FN(regenerateSpoofId)(JNIEnv*, jclass) {}

JNIEXPORT jboolean JNICALL JNI_FN(isHooked)(JNIEnv*, jclass) { return F.hooked.load(); }
JNIEXPORT jint JNICALL JNI_FN(getHooksInstalled)(JNIEnv*, jclass) { return F.hooksInstalled.load(); }
JNIEXPORT jint JNICALL JNI_FN(getHooksTotal)(JNIEnv*, jclass) { return F.hooksTotal.load(); }
JNIEXPORT jint JNICALL JNI_FN(getFaultsRecovered)(JNIEnv*, jclass) { return F.faultsRecovered.load(); }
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
