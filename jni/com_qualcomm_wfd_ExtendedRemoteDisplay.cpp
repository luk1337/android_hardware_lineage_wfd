/*
 * SPDX-FileCopyrightText: 2012 The Android Open Source Project
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "ExtendedRemoteDisplay"

#include <android_runtime/AndroidRuntime.h>
#include <android_runtime/Log.h>
#include <android_runtime/android_view_Surface.h>
#include <gui/Flags.h>
#include <gui/Surface.h>
#include <media/IRemoteDisplayClient.h>
#include <media/stagefright/foundation/ALooper.h>
#include <nativehelper/JNIHelp.h>
#include <nativehelper/ScopedUtfChars.h>
#include <utils/Log.h>

#include "ANetworkSession.h"
#include "source/WifiDisplaySource.h"
#include "uibc/UibcServer.h"

namespace android {

static const char* const kClassName = "com/qualcomm/wfd/ExtendedRemoteDisplay";

static struct {
    jmethodID notifyDisplayConnected;
    jmethodID notifyDisplayDisconnected;
    jmethodID notifyDisplayError;
    jmethodID notifyUibcTouchEvent;
    jmethodID notifyUibcKeyEvent;
    jmethodID notifyUibcScrollEvent;
} gClassInfo;

static void checkAndClearExceptionFromCallback(JNIEnv* env, const char* methodName) {
    if (env->ExceptionCheck()) {
        ALOGE("An exception was thrown by callback '%s'.", methodName);
        LOGE_EX(env);
        env->ExceptionClear();
    }
}

class NativeRemoteDisplayClient : public BnRemoteDisplayClient, public UibcServer::Listener {
  public:
    NativeRemoteDisplayClient(JNIEnv* env, jobject obj) : mObjGlobal(env->NewGlobalRef(obj)) {}

    void onDisplayConnected(const sp<MediaSurfaceType>& surface, uint32_t width, uint32_t height,
                            uint32_t flags, uint32_t session) override {
        JNIEnv* env = AndroidRuntime::getJNIEnv();

#if COM_ANDROID_GRAPHICS_LIBGUI_FLAGS(WB_MEDIA_MIGRATION)
        jobject surfaceObj = android_view_Surface_createFromSurface(env, surface);
#else
        jobject surfaceObj = android_view_Surface_createFromIGraphicBufferProducer(env, surface);
#endif
        if (surfaceObj == nullptr) {
            ALOGE("Could not create Surface from %p", surface.get());
            return;
        }

        env->CallVoidMethod(mObjGlobal, gClassInfo.notifyDisplayConnected, surfaceObj, width,
                            height, flags, session);
        env->DeleteLocalRef(surfaceObj);
        checkAndClearExceptionFromCallback(env, "notifyDisplayConnected");
    }

    void onDisplayDisconnected() override {
        JNIEnv* env = AndroidRuntime::getJNIEnv();
        env->CallVoidMethod(mObjGlobal, gClassInfo.notifyDisplayDisconnected);
        checkAndClearExceptionFromCallback(env, "notifyDisplayDisconnected");
    }

    void onDisplayError(int32_t error) override {
        JNIEnv* env = AndroidRuntime::getJNIEnv();
        env->CallVoidMethod(mObjGlobal, gClassInfo.notifyDisplayError, error);
        checkAndClearExceptionFromCallback(env, "notifyDisplayError");
    }

    void onUibcEvent(const UibcEvent& event) override {
        JNIEnv* env = AndroidRuntime::getJNIEnv();

        switch (event.type) {
            case UibcEvent::TOUCH_DOWN:
            case UibcEvent::TOUCH_UP:
            case UibcEvent::TOUCH_MOVE: {
                jsize count = event.pointers.size();
                jintArray ids = env->NewIntArray(count);
                jintArray xs = env->NewIntArray(count);
                jintArray ys = env->NewIntArray(count);
                for (jsize i = 0; i < count; ++i) {
                    const UibcEvent::Pointer& p = event.pointers[i];
                    env->SetIntArrayRegion(ids, i, 1, &p.id);
                    env->SetIntArrayRegion(xs, i, 1, &p.x);
                    env->SetIntArrayRegion(ys, i, 1, &p.y);
                }
                env->CallVoidMethod(mObjGlobal, gClassInfo.notifyUibcTouchEvent,
                                    static_cast<jint>(event.type), ids, xs, ys);
                env->DeleteLocalRef(ids);
                env->DeleteLocalRef(xs);
                env->DeleteLocalRef(ys);
                checkAndClearExceptionFromCallback(env, "notifyUibcTouchEvent");
                break;
            }
            case UibcEvent::KEYBOARD_DOWN:
            case UibcEvent::KEYBOARD_UP:
                env->CallVoidMethod(mObjGlobal, gClassInfo.notifyUibcKeyEvent,
                                    static_cast<jint>(event.type), event.keyCode1, event.keyCode2);
                checkAndClearExceptionFromCallback(env, "notifyUibcKeyEvent");
                break;
            case UibcEvent::VSCROLL:
            case UibcEvent::HSCROLL:
                env->CallVoidMethod(mObjGlobal, gClassInfo.notifyUibcScrollEvent,
                                    static_cast<jint>(event.type), event.amount);
                checkAndClearExceptionFromCallback(env, "notifyUibcScrollEvent");
                break;
        }
    }

  protected:
    ~NativeRemoteDisplayClient() override {
        JNIEnv* env = AndroidRuntime::getJNIEnv();
        env->DeleteGlobalRef(mObjGlobal);
    }

  private:
    jobject mObjGlobal;
};

class NativeRemoteDisplay {
  public:
    NativeRemoteDisplay(const String16& opPackageName, const sp<NativeRemoteDisplayClient>& client,
                        const char* iface, bool r2)
        : mLooper(new ALooper), mNetSession(new ANetworkSession) {
        mLooper->setName("wfd_looper");

        mSource = new WifiDisplaySource(opPackageName, mNetSession, client);
        mSource->setUibcListener(client);
        mSource->setR2Enabled(r2);
        mLooper->registerHandler(mSource);

        mNetSession->start();
        // Client callbacks are delivered on this looper, so it has to be able to call into Java.
        mLooper->start(false /* runOnCallingThread */, true /* canCallJava */);

        status_t err = mSource->start(iface);
        if (err != OK) {
            ALOGE("Failed to start WifiDisplaySource on %s: %d", iface, err);
        }
    }

    ~NativeRemoteDisplay() {
        mSource->stop();
        mLooper->unregisterHandler(mSource->id());
        mSource.clear();

        mLooper->stop();
        mNetSession->stop();
    }

    void pause() { mSource->pause(); }
    void resume() { mSource->resume(); }

  private:
    sp<ALooper> mLooper;
    sp<ANetworkSession> mNetSession;
    sp<WifiDisplaySource> mSource;
};

static jlong nativeListen(JNIEnv* env, jobject obj, jstring ifaceStr, jstring opPackageNameStr,
                          jboolean r2) {
    ScopedUtfChars iface(env, ifaceStr);
    ScopedUtfChars opPackageName(env, opPackageNameStr);

    sp<NativeRemoteDisplayClient> client = new NativeRemoteDisplayClient(env, obj);
    auto* display =
            new NativeRemoteDisplay(String16(opPackageName.c_str()), client, iface.c_str(), r2);
    return reinterpret_cast<jlong>(display);
}

static void nativeDispose(JNIEnv*, jobject, jlong ptr) {
    delete reinterpret_cast<NativeRemoteDisplay*>(ptr);
}

static void nativePause(JNIEnv*, jobject, jlong ptr) {
    reinterpret_cast<NativeRemoteDisplay*>(ptr)->pause();
}

static void nativeResume(JNIEnv*, jobject, jlong ptr) {
    reinterpret_cast<NativeRemoteDisplay*>(ptr)->resume();
}

static const JNINativeMethod gMethods[] = {
        {"nativeListen", "(Ljava/lang/String;Ljava/lang/String;Z)J", (void*)nativeListen},
        {"nativeDispose", "(J)V", (void*)nativeDispose},
        {"nativePause", "(J)V", (void*)nativePause},
        {"nativeResume", "(J)V", (void*)nativeResume},
};

}  // namespace android

using namespace android;

jint JNI_OnLoad(JavaVM* vm, void* /* reserved */) {
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        return JNI_ERR;
    }

    jclass clazz = env->FindClass(kClassName);
    if (clazz == nullptr) {
        ALOGE("Can't find %s", kClassName);
        return JNI_ERR;
    }

    gClassInfo.notifyDisplayConnected =
            env->GetMethodID(clazz, "notifyDisplayConnected", "(Landroid/view/Surface;IIII)V");
    gClassInfo.notifyDisplayDisconnected =
            env->GetMethodID(clazz, "notifyDisplayDisconnected", "()V");
    gClassInfo.notifyDisplayError = env->GetMethodID(clazz, "notifyDisplayError", "(I)V");
    gClassInfo.notifyUibcTouchEvent = env->GetMethodID(clazz, "notifyUibcTouchEvent", "(I[I[I[I)V");
    gClassInfo.notifyUibcKeyEvent = env->GetMethodID(clazz, "notifyUibcKeyEvent", "(III)V");
    gClassInfo.notifyUibcScrollEvent = env->GetMethodID(clazz, "notifyUibcScrollEvent", "(II)V");
    if (gClassInfo.notifyDisplayConnected == nullptr ||
        gClassInfo.notifyDisplayDisconnected == nullptr ||
        gClassInfo.notifyDisplayError == nullptr || gClassInfo.notifyUibcTouchEvent == nullptr ||
        gClassInfo.notifyUibcKeyEvent == nullptr || gClassInfo.notifyUibcScrollEvent == nullptr) {
        return JNI_ERR;
    }

    if (jniRegisterNativeMethods(env, kClassName, gMethods, NELEM(gMethods)) < 0) {
        return JNI_ERR;
    }

    return JNI_VERSION_1_6;
}
