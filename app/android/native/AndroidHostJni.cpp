// AndroidHost over JNI (ROADMAP 14.2.2, ADR-0251, ADR-0286). Spike stage: no natives yet.

#include <jni.h>

namespace unsignedhx::android {

bool RegisterAndroidHostNatives(JavaVM*, JNIEnv*) { return true; }

} // namespace unsignedhx::android
