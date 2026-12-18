// JNI surface for com.ipadownload.core.NativeBridge and shared JNI helpers.
//
// Kotlin calls call(method, argsJson, operationId, listener) on a background
// thread; the result is always a JSON envelope. Progress events are delivered
// to listener.onEvent(json) from the calling thread or an engine helper thread.
#include <jni.h>
#include <pthread.h>

#include <memory>

#include "core/error.h"
#include "core/log.h"
#include "engine/engine.h"
#include "engine/failure.h"
#include "platform/android/jni_env.h"

namespace ipa::android {
namespace {

JavaVM* g_vm = nullptr;
jclass g_http = nullptr;
jclass g_http_call = nullptr;
jclass g_http_response = nullptr;
jclass g_listener = nullptr;
jclass g_string = nullptr;
jmethodID g_describe = nullptr;
jmethodID g_on_event = nullptr;
pthread_key_t g_detach_key;

void detach_thread(void*) {
    if (g_vm) g_vm->DetachCurrentThread();
}

jclass global_class(JNIEnv* env, const char* name) {
    jclass local = env->FindClass(name);
    if (!local) {
        env->ExceptionClear();
        return nullptr;
    }
    auto global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    return global;
}

}  // namespace

JavaVM* vm() { return g_vm; }

JNIEnv* env() {
    JNIEnv* env = nullptr;
    jint status = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_OK) return env;
    if (status != JNI_EDETACHED) bail("JNI environment unavailable");
    JavaVMAttachArgs args{JNI_VERSION_1_6, "ipaengine-worker", nullptr};
    if (g_vm->AttachCurrentThread(&env, &args) != JNI_OK) bail("attach native thread to the JVM");
    // Detach automatically when this native thread exits.
    pthread_setspecific(g_detach_key, env);
    return env;
}

jclass native_http_class() { return g_http; }
jclass native_http_call_class() { return g_http_call; }
jclass native_http_response_class() { return g_http_response; }
jclass native_listener_class() { return g_listener; }
jclass java_string_class() { return g_string; }

std::string to_string(JNIEnv* env, jstring value) {
    if (!value) return {};
    // GetStringUTFChars yields modified UTF-8; go through UTF-16 for exactness.
    jsize length = env->GetStringLength(value);
    const jchar* chars = env->GetStringChars(value, nullptr);
    if (!chars) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return {};
    }
    std::string out;
    out.reserve(size_t(length));
    for (jsize i = 0; i < length; ++i) {
        uint32_t cp = chars[i];
        if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < length && chars[i + 1] >= 0xdc00 && chars[i + 1] <= 0xdfff) {
            cp = 0x10000 + ((cp - 0xd800) << 10) + (chars[i + 1] - 0xdc00);
            ++i;
        } else if (cp >= 0xd800 && cp <= 0xdfff) {
            cp = 0xfffd;
        }
        if (cp < 0x80) {
            out += char(cp);
        } else if (cp < 0x800) {
            out += char(0xc0 | (cp >> 6));
            out += char(0x80 | (cp & 0x3f));
        } else if (cp < 0x10000) {
            out += char(0xe0 | (cp >> 12));
            out += char(0x80 | ((cp >> 6) & 0x3f));
            out += char(0x80 | (cp & 0x3f));
        } else {
            out += char(0xf0 | (cp >> 18));
            out += char(0x80 | ((cp >> 12) & 0x3f));
            out += char(0x80 | ((cp >> 6) & 0x3f));
            out += char(0x80 | (cp & 0x3f));
        }
    }
    env->ReleaseStringChars(value, chars);
    return out;
}

jstring to_jstring(JNIEnv* env, const std::string& value) {
    // Decode UTF-8 (lossy) to UTF-16 so arbitrary engine text is safe for JNI.
    std::u16string units;
    units.reserve(value.size());
    size_t i = 0;
    auto byte = [&](size_t k) { return uint8_t(value[k]); };
    while (i < value.size()) {
        uint32_t c = byte(i);
        uint32_t cp = 0xfffd;
        size_t n = 1;
        if (c < 0x80) {
            cp = c;
        } else {
            size_t need = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
            if (need && i + need <= value.size()) {
                uint32_t v = need == 2 ? (c & 0x1f) : need == 3 ? (c & 0x0f) : (c & 0x07);
                bool ok = true;
                for (size_t k = 1; k < need; ++k) {
                    if ((byte(i + k) & 0xc0) != 0x80) {
                        ok = false;
                        break;
                    }
                    v = v << 6 | (byte(i + k) & 0x3f);
                }
                uint32_t min = need == 2 ? 0x80 : need == 3 ? 0x800 : 0x10000;
                if (ok && v >= min && v <= 0x10ffff && !(v >= 0xd800 && v <= 0xdfff)) {
                    cp = v;
                    n = need;
                }
            }
        }
        i += n;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            units += char16_t(0xd800 + (cp >> 10));
            units += char16_t(0xdc00 + (cp & 0x3ff));
        } else {
            units += char16_t(cp);
        }
    }
    return env->NewString(reinterpret_cast<const jchar*>(units.data()), jsize(units.size()));
}

std::string take_exception(JNIEnv* env, jthrowable* out) {
    if (!env->ExceptionCheck()) return {};
    jthrowable error = env->ExceptionOccurred();
    env->ExceptionClear();
    std::string text = "Java exception";
    if (g_http && g_describe) {
        auto value = static_cast<jstring>(env->CallStaticObjectMethod(g_http, g_describe, error));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        } else if (value) {
            text = to_string(env, value);
            env->DeleteLocalRef(value);
        }
    }
    if (out) *out = error;
    else env->DeleteLocalRef(error);
    return text;
}

}  // namespace ipa::android

using namespace ipa;

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    android::g_vm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    pthread_key_create(&android::g_detach_key, android::detach_thread);
    android::g_http = android::global_class(env, "com/ipadownload/core/NativeHttp");
    android::g_http_call = android::global_class(env, "com/ipadownload/core/NativeHttpCall");
    android::g_http_response = android::global_class(env, "com/ipadownload/core/NativeHttpResponse");
    android::g_listener = android::global_class(env, "com/ipadownload/core/NativeListener");
    android::g_string = android::global_class(env, "java/lang/String");
    if (android::g_http) {
        android::g_describe =
            env->GetStaticMethodID(android::g_http, "describe", "(Ljava/lang/Throwable;)Ljava/lang/String;");
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    if (android::g_listener) {
        android::g_on_event = env->GetMethodID(android::g_listener, "onEvent", "(Ljava/lang/String;)V");
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    if (!android::g_http || !android::g_http_call || !android::g_http_response || !android::g_listener ||
        !android::g_string || !android::g_describe || !android::g_on_event) {
        log::error("JNI_OnLoad: required Kotlin classes are missing");
        return JNI_ERR;
    }
    android::register_http_client();
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT jstring JNICALL Java_com_ipadownload_core_NativeBridge_init(JNIEnv* env, jclass,
                                                                                  jstring config) {
    try {
        std::string text = android::to_string(env, config);
        std::string result = engine::init(text);
        return android::to_jstring(env, result);
    } catch (...) {
        return android::to_jstring(env, engine::error_envelope(current_error()).dump());
    }
}

extern "C" JNIEXPORT jstring JNICALL Java_com_ipadownload_core_NativeBridge_call(JNIEnv* env, jclass,
                                                                                  jstring method, jstring args,
                                                                                  jlong operation, jobject listener) {
    try {
        std::string name = android::to_string(env, method);
        std::string arguments = android::to_string(env, args);
        engine::Emit emit;
        if (listener) {
            // Owns one global reference; constructed in place and never copied, so
            // the reference is deleted exactly once (from any attached thread).
            struct Target {
                explicit Target(jobject global) : ref(global) {}
                Target(const Target&) = delete;
                Target& operator=(const Target&) = delete;
                ~Target() {
                    try {
                        if (ref) android::env()->DeleteGlobalRef(ref);
                    } catch (...) {
                    }
                }
                jobject ref;
            };
            jobject global = env->NewGlobalRef(listener);
            if (global) {
                auto target = std::make_shared<Target>(global);
                emit = [target](const Json& event) {
                    try {
                        JNIEnv* env = android::env();
                        android::LocalFrame frame(env, 8);
                        jstring text = android::to_jstring(env, event.dump());
                        if (text) env->CallVoidMethod(target->ref, android::g_on_event, text);
                        if (env->ExceptionCheck()) env->ExceptionClear();
                    } catch (...) {
                    }
                };
            }
        }
        std::string result = engine::call(name, arguments, int64_t(operation), std::move(emit));
        return android::to_jstring(env, result);
    } catch (...) {
        return android::to_jstring(env, engine::error_envelope(current_error()).dump());
    }
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_ipadownload_core_NativeBridge_cancel(JNIEnv*, jclass,
                                                                                    jlong operation) {
    try {
        return engine::cancel(int64_t(operation)) ? JNI_TRUE : JNI_FALSE;
    } catch (...) {
        return JNI_FALSE;
    }
}
