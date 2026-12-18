// ipa::http::Client backed by Kotlin NativeHttp (OkHttp) over JNI.
#include <jni.h>

#include <atomic>
#include <cstring>
#include "core/fmt.h"
#include <mutex>

#include "core/http.h"
#include "core/operation.h"
#include "core/strings.h"
#include "platform/android/jni_env.h"

namespace ipa::android {
namespace {

struct Methods {
    jmethodID prepare = nullptr;
    jmethodID call_execute = nullptr;
    jmethodID call_cancel = nullptr;
    jfieldID status = nullptr;
    jfieldID url = nullptr;
    jfieldID content_length = nullptr;
    jfieldID headers = nullptr;
    jmethodID read = nullptr;
    jmethodID cancel = nullptr;
    jmethodID close = nullptr;
};

const Methods& methods() {
    static Methods m = [] {
        JNIEnv* e = env();
        Methods out;
        out.prepare = e->GetStaticMethodID(
            native_http_class(), "prepare",
            "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[BZJJJZ)Lcom/ipadownload/core/NativeHttpCall;");
        jclass call = native_http_call_class();
        out.call_execute = e->GetMethodID(call, "execute", "()Lcom/ipadownload/core/NativeHttpResponse;");
        out.call_cancel = e->GetMethodID(call, "cancel", "()V");
        jclass response = native_http_response_class();
        out.status = e->GetFieldID(response, "status", "I");
        out.url = e->GetFieldID(response, "url", "Ljava/lang/String;");
        out.content_length = e->GetFieldID(response, "contentLength", "J");
        out.headers = e->GetFieldID(response, "headers", "[Ljava/lang/String;");
        out.read = e->GetMethodID(response, "read", "([BI)I");
        out.cancel = e->GetMethodID(response, "cancel", "()V");
        out.close = e->GetMethodID(response, "close", "()V");
        if (!out.prepare || !out.call_execute || !out.call_cancel || !out.status || !out.url || !out.content_length ||
            !out.headers || !out.read || !out.cancel || !out.close) {
            e->ExceptionClear();
            bail("NativeHttp JNI bindings are missing");
        }
        return out;
    }();
    return m;
}

[[noreturn]] void throw_transport(const std::string& described) {
    if (op::is_cancelled()) op::throw_cancelled();
    auto bar = described.find('|');
    std::string flavor = bar == std::string::npos ? "other" : described.substr(0, bar);
    std::string message = bar == std::string::npos ? described : described.substr(bar + 1);
    if (flavor == "cancelled") flavor = "other";
    throw http::network_error(ipa::fmt("HTTP request failed: {}", message), flavor);
}

struct GlobalRef {
    jobject ref = nullptr;
    GlobalRef() = default;
    explicit GlobalRef(jobject value) : ref(value) {}
    GlobalRef(const GlobalRef&) = delete;
    GlobalRef& operator=(const GlobalRef&) = delete;
    ~GlobalRef() { reset(); }
    void reset(jobject value = nullptr) {
        if (ref) {
            try {
                env()->DeleteGlobalRef(ref);
            } catch (...) {
            }
        }
        ref = value;
    }
    jobject get() const { return ref; }
};

struct ResponseRef {
    GlobalRef ref;
    ~ResponseRef() {
        if (ref.get()) {
            try {
                JNIEnv* e = env();
                e->CallVoidMethod(ref.get(), methods().close);
                if (e->ExceptionCheck()) e->ExceptionClear();
            } catch (...) {
            }
        }
    }
    jobject get() const { return ref.get(); }
};

struct CancelHookGuard {
    std::shared_ptr<op::Operation> op;
    uint64_t hook = 0;
    CancelHookGuard() = default;
    CancelHookGuard(const CancelHookGuard&) = delete;
    CancelHookGuard& operator=(const CancelHookGuard&) = delete;
    void install(std::shared_ptr<const op::Operation> current, std::function<void()> callback) {
        if (!current) return;
        op = std::const_pointer_cast<op::Operation>(std::move(current));
        hook = op->add_cancel_hook(std::move(callback));
    }
    ~CancelHookGuard() {
        if (op) op->remove_cancel_hook(hook);
    }
};

class JniStream final : public http::StreamResponse {
public:
    explicit JniStream(const http::Request& request) {
        JNIEnv* e = env();
        const Methods& m = methods();
        LocalFrame frame(e, 32);
        jstring method = to_jstring(e, request.method);
        jstring url_text = to_jstring(e, request.url);
        const auto& items = request.headers.items();
        jobjectArray header_array = e->NewObjectArray(jsize(items.size() * 2), java_string_class(), nullptr);
        if (!method || !url_text || !header_array || e->ExceptionCheck()) {
            std::string described = take_exception(e);
            bail(described.empty() ? "allocate JNI request objects" : described);
        }
        for (size_t i = 0; i < items.size(); ++i) {
            jstring name = to_jstring(e, items[i].first);
            jstring value = to_jstring(e, items[i].second);
            if (!name || !value || e->ExceptionCheck()) {
                std::string described = take_exception(e);
                bail(described.empty() ? "allocate JNI header strings" : described);
            }
            e->SetObjectArrayElement(header_array, jsize(i * 2), name);
            e->SetObjectArrayElement(header_array, jsize(i * 2 + 1), value);
            e->DeleteLocalRef(name);
            e->DeleteLocalRef(value);
        }
        jbyteArray body = nullptr;
        if (request.body) {
            body = e->NewByteArray(jsize(request.body->size()));
            if (!body || e->ExceptionCheck()) {
                std::string described = take_exception(e);
                bail(described.empty() ? "allocate JNI request body" : described);
            }
            e->SetByteArrayRegion(body, 0, jsize(request.body->size()),
                                  reinterpret_cast<const jbyte*>(request.body->data()));
        }
        jobject prepared = e->CallStaticObjectMethod(
            native_http_class(), m.prepare, method, url_text, header_array, body, jboolean(request.follow_redirects),
            jlong(request.timeout.count()), jlong(request.connect_timeout.count()),
            jlong(request.read_timeout.count()), jboolean(request.decompress));
        if (e->ExceptionCheck() || !prepared) {
            std::string described = take_exception(e);
            throw_transport(described.empty() ? "other|prepare failed" : described);
        }
        call_.reset(e->NewGlobalRef(prepared));
        if (!call_.get()) bail("allocate JNI global reference for HTTP call");
        // Wire cancellation BEFORE execute() so stalled DNS/TCP/TLS/header waits abort immediately.
        if (auto op = op::current()) {
            jobject target = call_.get();
            cancel_guard_.install(std::move(op), [target] { cancel_call(target); });
        }
        jobject response = e->CallObjectMethod(call_.get(), m.call_execute);
        if (e->ExceptionCheck() || !response) {
            std::string described = take_exception(e);
            throw_transport(described.empty() ? "other|no response" : described);
        }
        response_.ref.reset(e->NewGlobalRef(response));
        if (!response_.get()) bail("allocate JNI global reference for HTTP response");
        status = e->GetIntField(response, m.status);
        content_length = e->GetLongField(response, m.content_length);
        url = to_string(e, static_cast<jstring>(e->GetObjectField(response, m.url)));
        auto header_values = static_cast<jobjectArray>(e->GetObjectField(response, m.headers));
        jsize count = header_values ? e->GetArrayLength(header_values) : 0;
        for (jsize i = 0; i + 1 < count; i += 2) {
            auto name = static_cast<jstring>(e->GetObjectArrayElement(header_values, i));
            auto value = static_cast<jstring>(e->GetObjectArrayElement(header_values, i + 1));
            headers.add(to_string(e, name), to_string(e, value));
            e->DeleteLocalRef(name);
            e->DeleteLocalRef(value);
        }
        jbyteArray local_buf = e->NewByteArray(kChunk);
        if (!local_buf || e->ExceptionCheck()) {
            std::string described = take_exception(e);
            bail(described.empty() ? "allocate JNI read buffer" : described);
        }
        buffer_.reset(e->NewGlobalRef(local_buf));
        if (!buffer_.get()) bail("allocate JNI global reference for read buffer");
    }

    ~JniStream() override = default;

    size_t read(uint8_t* out, size_t size) override {
        if (size == 0) return 0;
        if (op::is_cancelled()) op::throw_cancelled();
        JNIEnv* e = env();
        jint want = jint(std::min<size_t>(size, size_t(kChunk)));
        jint got = e->CallIntMethod(response_.get(), methods().read, static_cast<jbyteArray>(buffer_.get()), want);
        if (e->ExceptionCheck()) {
            std::string described = take_exception(e);
            throw_transport(described);
        }
        if (got <= 0) return 0;
        http::add_bytes_received(uint64_t(got));
        e->GetByteArrayRegion(static_cast<jbyteArray>(buffer_.get()), 0, got, reinterpret_cast<jbyte*>(out));
        return size_t(got);
    }

    void cancel() override { cancel_call(call_.get()); }

private:
    static constexpr jsize kChunk = 256 * 1024;

    static void cancel_call(jobject target) {
        if (!target) return;
        try {
            JNIEnv* e = env();
            e->CallVoidMethod(target, methods().call_cancel);
            if (e->ExceptionCheck()) e->ExceptionClear();
        } catch (...) {
        }
    }

    // Declaration order controls teardown order:
    // cancel_guard_ unregisters before call_ is released; response_ closes before call_ is released.
    GlobalRef call_;
    GlobalRef buffer_;
    ResponseRef response_;
    CancelHookGuard cancel_guard_;
};

class JniClient final : public http::Client {
public:
    http::Response send(const http::Request& request, size_t max_body) override {
        op::check();
        JniStream stream(request);
        http::Response response;
        response.status = stream.status;
        response.headers = stream.headers;
        response.url = stream.url;
        response.content_length = stream.content_length;
        if (stream.content_length > 0) {
            response.body.reserve(
                size_t(std::min<uint64_t>(uint64_t(stream.content_length), std::min<uint64_t>(max_body, 1u << 20))));
        }
        uint8_t buffer[64 * 1024];
        for (;;) {
            size_t count = stream.read(buffer, sizeof buffer);
            if (count == 0) break;
            if (count > max_body - response.body.size())
                bail(ipa::fmt("HTTP response body exceeds {} bytes", max_body));
            response.body.insert(response.body.end(), buffer, buffer + count);
        }
        return response;
    }

    std::unique_ptr<http::StreamResponse> open(const http::Request& request) override {
        op::check();
        return std::make_unique<JniStream>(request);
    }
};

}  // namespace

void register_http_client() { http::set_client(std::make_shared<JniClient>()); }

}  // namespace ipa::android
