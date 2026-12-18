// JNI environment helpers shared by the Android bridge files.
#pragma once

#include <jni.h>

#include <string>

namespace ipa::android {

// The process JavaVM (set in JNI_OnLoad).
JavaVM* vm();
// JNIEnv for the current thread, attaching native threads on demand (they are
// detached automatically when the thread exits).
JNIEnv* env();

// Global class references resolved in JNI_OnLoad (app class loader).
jclass native_http_class();
jclass native_http_call_class();
jclass native_http_response_class();
jclass native_listener_class();
jclass java_string_class();

std::string to_string(JNIEnv* env, jstring value);
jstring to_jstring(JNIEnv* env, const std::string& value);

// Clears a pending Java exception, returning "Class: message" (or "" if none).
std::string take_exception(JNIEnv* env, jthrowable* out = nullptr);

// Local reference frame guard.
class LocalFrame {
public:
    LocalFrame(JNIEnv* env, jint capacity) : env_(env), pushed_(env_->PushLocalFrame(capacity) == JNI_OK) {}
    ~LocalFrame() {
        if (pushed_) env_->PopLocalFrame(nullptr);
    }
    LocalFrame(const LocalFrame&) = delete;
    LocalFrame& operator=(const LocalFrame&) = delete;

private:
    JNIEnv* env_;
    bool pushed_;
};

void register_http_client();

}  // namespace ipa::android
