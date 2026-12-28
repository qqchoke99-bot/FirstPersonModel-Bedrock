#include "DexUi.hpp"

#include <dlfcn.h>
#include <jni.h>

#include "generated/dex.h"

namespace fpm::ui {
namespace {
Callbacks gCb;
jclass gScreen;
jmethodID gOpen;

void trace(const char* step) {
    if (gCb.trace) gCb.trace(step);
}

jstring jGet(JNIEnv* e, jclass) { return e->NewStringUTF(gCb.get().c_str()); }
jstring jHeld(JNIEnv* e, jclass) { return e->NewStringUTF(gCb.held().c_str()); }
void jSet(JNIEnv* e, jclass, jstring k, jstring v) {
    const char* ck = e->GetStringUTFChars(k, nullptr);
    const char* cv = e->GetStringUTFChars(v, nullptr);
    if (ck && cv) gCb.set(ck, cv);
    if (ck) e->ReleaseStringUTFChars(k, ck);
    if (cv) e->ReleaseStringUTFChars(v, cv);
}

bool failed(JNIEnv* e) {
    if (!e->ExceptionCheck()) return false;
    e->ExceptionDescribe();
    e->ExceptionClear();
    return true;
}

JNIEnv* env() {
    void* lib = dlopen("libnativehelper.so", RTLD_NOW); // public since Android 12
    if (!lib) return nullptr;
    auto getVms = reinterpret_cast<jint (*)(JavaVM**, jsize, jsize*)>(dlsym(lib, "JNI_GetCreatedJavaVMs"));
    JavaVM* vm = nullptr;
    jsize n = 0;
    if (!getVms || getVms(&vm, 1, &n) != JNI_OK || n < 1) return nullptr;
    JNIEnv* e = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK &&
        vm->AttachCurrentThread(&e, nullptr) != JNI_OK)
        return nullptr;
    return e;
}

bool load(JNIEnv* e) {
    jclass loaderBase = e->FindClass("java/lang/ClassLoader");
    jobject parent = e->CallStaticObjectMethod(
        loaderBase, e->GetStaticMethodID(loaderBase, "getSystemClassLoader", "()Ljava/lang/ClassLoader;"));
    jobject buf = e->NewDirectByteBuffer(const_cast<unsigned char*>(kDex), sizeof kDex);
    jclass dexCls = e->FindClass("dalvik/system/InMemoryDexClassLoader");
    if (failed(e) || !dexCls) { trace("ui: InMemoryDexClassLoader missing"); return false; }
    trace("ui: dex loader class found");
    jobject loader = e->NewObject(
        dexCls, e->GetMethodID(dexCls, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V"), buf, parent);
    jmethodID find = e->GetMethodID(loaderBase, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (failed(e) || !loader) { trace("ui: dex loader init failed"); return false; }
    trace("ui: dex loader created");
    auto cls = static_cast<jclass>(e->CallObjectMethod(loader, find, e->NewStringUTF("fpm.SettingsScreen")));
    if (failed(e) || !cls) { trace("ui: SettingsScreen class not found"); return false; }
    trace("ui: SettingsScreen class found");
    const JNINativeMethod natives[] = {
        {const_cast<char*>("nativeGet"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(jGet)},
        {const_cast<char*>("nativeHeld"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(jHeld)},
        {const_cast<char*>("nativeSet"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"),
         reinterpret_cast<void*>(jSet)},
    };
    if (e->RegisterNatives(cls, natives, 3) != JNI_OK || failed(e)) { trace("ui: RegisterNatives failed"); return false; }
    trace("ui: natives registered");
    gOpen = e->GetStaticMethodID(cls, "open", "()V");
    if (failed(e) || !gOpen) { trace("ui: open() method not found"); return false; }
    gScreen = static_cast<jclass>(e->NewGlobalRef(cls));
    return gScreen != nullptr;
}
}

bool open(const Callbacks& callbacks) {
    gCb = callbacks;
    trace("ui: open requested");
    JNIEnv* e = env();
    if (!e) { trace("ui: no JNIEnv"); return false; }
    trace("ui: JNIEnv ok");
    if (!gScreen) {
        trace("ui: loading settings dex");
        if (!load(e)) { trace("ui: load failed"); return false; }
        trace("ui: settings dex loaded");
    }
    trace("ui: calling Java open()");
    e->CallStaticVoidMethod(gScreen, gOpen);
    if (failed(e)) { trace("ui: Java open() threw"); return false; }
    trace("ui: Java open() returned");
    return true;
}
}
