#pragma once
// AndroidHost: the engine's IAndroidHost on Android (ROADMAP 14.2.2, ADR-0251, ADR-0293). It calls
// the static methods of com.unsignedhub.unrecorded.AndroidHost through JNI, from any engine thread
// (each thread is attached to the JVM on first use and detached when it exits).

#include <jni.h>

#include <memory>

#include "app/android/native/EngineHost.h"
#include "engine/Public/Api/IAndroidHost.h"

namespace unsignedhx::android {

/** The process's host; null before JNI_OnLoad bound the Kotlin class. */
YTM_HOST_API std::shared_ptr<IAndroidHost> GetAndroidHost();

/** This thread's JNIEnv, attaching a native thread on first use (detached when it exits); null before JNI_OnLoad. */
JNIEnv* AttachedThreadEnv();

} // namespace unsignedhx::android
