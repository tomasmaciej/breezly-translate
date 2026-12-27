#include "breezly/engines/mlkit/mlkit_android_jni_bridge.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <type_traits>

namespace breezly::engines {
namespace {

// Android NDK declares AttachCurrentThread(JNIEnv**, void*), whereas desktop OpenJDK declares
// AttachCurrentThread(void**, void*). Resolve both signatures cleanly at compile time.
template <typename EnvArg>
jint attach_current_thread_impl(JavaVM* jvm, jint (JavaVM::*fn)(EnvArg**, void*), JNIEnv** out) {
    if constexpr (std::is_same_v<EnvArg, JNIEnv>) {
        return (jvm->*fn)(out, nullptr);
    } else {
        void* raw = nullptr;
        const jint rc = (jvm->*fn)(&raw, nullptr);
        *out = static_cast<JNIEnv*>(raw);
        return rc;
    }
}

// Auto-detaches native C++ worker threads from the JVM upon thread exit so repeated JNI calls
// avoid per-call AttachCurrentThread/DetachCurrentThread overhead in ART.
struct ThreadLocalJniAttachment {
    JavaVM* jvm = nullptr;

    ~ThreadLocalJniAttachment() {
        if (jvm) {
            jvm->DetachCurrentThread();
        }
    }
};

class JniEnvScope {
   public:
    explicit JniEnvScope(JavaVM* jvm) noexcept : jvm_(jvm) {
        if (!jvm_) {
            return;
        }
        void* raw_env = nullptr;
        const jint status = jvm_->GetEnv(&raw_env, JNI_VERSION_1_6);
        if (status == JNI_OK) {
            env_ = static_cast<JNIEnv*>(raw_env);
        } else if (status == JNI_EDETACHED) {
            JNIEnv* attached_env = nullptr;
            if (attach_current_thread_impl(jvm_, &JavaVM::AttachCurrentThread, &attached_env) ==
                JNI_OK) {
                env_ = attached_env;
                thread_local ThreadLocalJniAttachment tl_attach;
                if (tl_attach.jvm == nullptr || tl_attach.jvm == jvm_) {
                    tl_attach.jvm = jvm_;
                } else {
                    detach_on_exit_ = true;
                }
            }
        }
    }

    ~JniEnvScope() {
        if (detach_on_exit_ && jvm_) {
            jvm_->DetachCurrentThread();
        }
    }

    JniEnvScope(const JniEnvScope&) = delete;
    JniEnvScope& operator=(const JniEnvScope&) = delete;

    [[nodiscard]] JNIEnv* get() const noexcept {
        return env_;
    }
    explicit operator bool() const noexcept {
        return env_ != nullptr;
    }

   private:
    JavaVM* jvm_ = nullptr;
    JNIEnv* env_ = nullptr;
    bool detach_on_exit_ = false;
};

template <typename JRef>
class LocalRef {
   public:
    LocalRef(JNIEnv* env, JRef ref) noexcept : env_(env), ref_(ref) {}

    ~LocalRef() {
        if (env_ && ref_) {
            env_->DeleteLocalRef(ref_);
        }
    }

    LocalRef(const LocalRef&) = delete;
    LocalRef& operator=(const LocalRef&) = delete;

    [[nodiscard]] JRef get() const noexcept {
        return ref_;
    }
    explicit operator bool() const noexcept {
        return ref_ != nullptr;
    }

   private:
    JNIEnv* env_ = nullptr;
    JRef ref_ = nullptr;
};

bool has_pending_exception(JNIEnv* env) noexcept {
    return env != nullptr && env->ExceptionCheck() == JNI_TRUE;
}

bool clear_if_exception(JNIEnv* env) noexcept {
    if (has_pending_exception(env)) {
        env->ExceptionClear();
        return true;
    }
    return false;
}

// Guard NewStringUTF against non-ASCII or malformed bytes (CheckJNI aborts on invalid UTF-8).
bool is_ascii_lang_tag(const char* s) noexcept {
    if (!s || s[0] == '\0') {
        return false;
    }
    std::size_t len = 0;
    for (const char* p = s; *p != '\0'; ++p) {
        const auto ch = static_cast<unsigned char>(*p);
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        if (!ok || ++len > 64) {
            return false;
        }
    }
    return true;
}

struct AndroidMlKitContext {
    JavaVM* jvm = nullptr;
    jobject bridge_global_ref = nullptr;
    jmethodID supports_language_mid = nullptr;
    jmethodID model_status_mid = nullptr;
    jmethodID ensure_downloaded_mid = nullptr;
    jmethodID translate_utf8_mid = nullptr;
    jmethodID close_mid = nullptr;
    jmethodID ensure_downloaded_cancellable_mid = nullptr;
    jmethodID translate_utf8_cancellable_mid = nullptr;
    jmethodID cancel_operation_mid = nullptr;
    std::atomic<std::uint64_t> next_op_id{1};
};

jlong allocate_op_id(AndroidMlKitContext* ctx) noexcept {
    std::uint64_t raw =
        ctx->next_op_id.fetch_add(1, std::memory_order_relaxed) & 0x7FFFFFFFFFFFFFFFULL;
    if (raw == 0) {
        raw = ctx->next_op_id.fetch_add(1, std::memory_order_relaxed) & 0x7FFFFFFFFFFFFFFFULL;
        if (raw == 0) {
            raw = 1;
        }
    }
    return static_cast<jlong>(raw);
}

struct JniCancelState {
    AndroidMlKitContext* ctx = nullptr;
    jlong op_id = 0;
    std::mutex mu;
    bool armed = false;
    bool finished = false;
    std::atomic<bool> cancelled{false};
};

void jni_on_cancel(void* arg) {
    auto* st = static_cast<JniCancelState*>(arg);
    if (!st || !st->ctx || !st->ctx->cancel_operation_mid) {
        return;
    }
    st->cancelled.store(true, std::memory_order_release);
    std::lock_guard lk(st->mu);
    if (!st->armed || st->finished) {
        return;
    }
    JniEnvScope scope(st->ctx->jvm);
    if (!scope) {
        return;
    }
    JNIEnv* env = scope.get();
    if (has_pending_exception(env)) {
        return;
    }
    env->CallVoidMethod(st->ctx->bridge_global_ref, st->ctx->cancel_operation_mid, st->op_id);
    clear_if_exception(env);
}

class JniCancelScope {
   public:
    JniCancelScope(AndroidMlKitContext* ctx, jlong op_id, const MlKitCancelToken* cancel)
        : cancel_(cancel) {
        state_.ctx = ctx;
        state_.op_id = op_id;
        if (cancel_ && cancel_->register_callback && ctx && ctx->cancel_operation_mid &&
            op_id != 0) {
            reg_ = cancel_->register_callback(cancel_->ctx, &jni_on_cancel, &state_);
        }
    }

    ~JniCancelScope() {
        finish();
    }

    // Arms JNI cancel propagation right before entering Java/Kotlin. Returns false if already
    // cancelled so callers can abort without leaking a stale opId into earlyCancelledOps.
    [[nodiscard]] bool arm_unless_cancelled() noexcept {
        std::lock_guard lk(state_.mu);
        if (state_.cancelled.load(std::memory_order_acquire) ||
            (cancel_ && cancel_->is_cancelled && cancel_->is_cancelled(cancel_->ctx))) {
            return false;
        }
        state_.armed = true;
        return true;
    }

    void finish() noexcept {
        if (finished_called_) {
            return;
        }
        finished_called_ = true;
        {
            std::lock_guard lk(state_.mu);
            state_.finished = true;
        }
        if (cancel_ && cancel_->unregister_callback && reg_) {
            cancel_->unregister_callback(cancel_->ctx, reg_);
            reg_ = nullptr;
        }
    }

    [[nodiscard]] bool is_cancelled() const noexcept {
        if (state_.cancelled.load(std::memory_order_acquire)) {
            return true;
        }
        return cancel_ && cancel_->is_cancelled && cancel_->is_cancelled(cancel_->ctx);
    }

    JniCancelScope(const JniCancelScope&) = delete;
    JniCancelScope& operator=(const JniCancelScope&) = delete;

   private:
    const MlKitCancelToken* cancel_ = nullptr;
    JniCancelState state_{};
    void* reg_ = nullptr;
    bool finished_called_ = false;
};

bool jni_supports_language(void* user_data, const char* lang_code) {
    auto* ctx = static_cast<AndroidMlKitContext*>(user_data);
    if (!ctx || !is_ascii_lang_tag(lang_code)) {
        return false;
    }
    JniEnvScope scope(ctx->jvm);
    if (!scope) {
        return false;
    }
    JNIEnv* env = scope.get();
    if (has_pending_exception(env)) {
        return false;
    }
    LocalRef<jstring> j_lang(env, env->NewStringUTF(lang_code));
    if (clear_if_exception(env) || !j_lang) {
        return false;
    }
    const jboolean supported =
        env->CallBooleanMethod(ctx->bridge_global_ref, ctx->supports_language_mid, j_lang.get());
    if (clear_if_exception(env)) {
        return false;
    }
    return supported == JNI_TRUE;
}

int jni_model_status(void* user_data, const char* source_lang, const char* target_lang) {
    auto* ctx = static_cast<AndroidMlKitContext*>(user_data);
    if (!ctx || !source_lang || !target_lang) {
        return kMlKitCBridgeError;
    }
    if (!is_ascii_lang_tag(source_lang) || !is_ascii_lang_tag(target_lang)) {
        return 3;  // unavailable
    }
    JniEnvScope scope(ctx->jvm);
    if (!scope) {
        return kMlKitCBridgeError;
    }
    JNIEnv* env = scope.get();
    if (has_pending_exception(env)) {
        return kMlKitCBridgeError;
    }
    LocalRef<jstring> j_src(env, env->NewStringUTF(source_lang));
    if (clear_if_exception(env) || !j_src) {
        return kMlKitCBridgeError;
    }
    LocalRef<jstring> j_dst(env, env->NewStringUTF(target_lang));
    if (clear_if_exception(env) || !j_dst) {
        return kMlKitCBridgeError;
    }
    const jint status =
        env->CallIntMethod(ctx->bridge_global_ref, ctx->model_status_mid, j_src.get(), j_dst.get());
    if (clear_if_exception(env)) {
        return kMlKitCBridgeError;
    }
    return static_cast<int>(status);
}

int jni_ensure_downloaded_impl(void* user_data, const char* source_lang, const char* target_lang,
                               bool require_wifi, const MlKitCancelToken* cancel) {
    auto* ctx = static_cast<AndroidMlKitContext*>(user_data);
    if (!ctx || !is_ascii_lang_tag(source_lang) || !is_ascii_lang_tag(target_lang)) {
        return kMlKitCBridgeError;
    }
    if (cancel && cancel->is_cancelled && cancel->is_cancelled(cancel->ctx)) {
        return kMlKitCBridgeCancelled;
    }
    JniEnvScope scope(ctx->jvm);
    if (!scope) {
        return kMlKitCBridgeError;
    }
    JNIEnv* env = scope.get();
    if (has_pending_exception(env)) {
        return kMlKitCBridgeError;
    }
    LocalRef<jstring> j_src(env, env->NewStringUTF(source_lang));
    if (clear_if_exception(env) || !j_src) {
        return kMlKitCBridgeError;
    }
    LocalRef<jstring> j_dst(env, env->NewStringUTF(target_lang));
    if (clear_if_exception(env) || !j_dst) {
        return kMlKitCBridgeError;
    }

    const bool use_cancellable = cancel != nullptr &&
                                 ctx->ensure_downloaded_cancellable_mid != nullptr &&
                                 ctx->cancel_operation_mid != nullptr;
    const jlong op_id = use_cancellable ? allocate_op_id(ctx) : 0;
    JniCancelScope cancel_scope(ctx, op_id, use_cancellable ? cancel : nullptr);
    if (!cancel_scope.arm_unless_cancelled()) {
        return kMlKitCBridgeCancelled;
    }

    const jboolean j_wifi = static_cast<jboolean>(require_wifi ? JNI_TRUE : JNI_FALSE);
    const jint rc =
        use_cancellable
            ? env->CallIntMethod(ctx->bridge_global_ref, ctx->ensure_downloaded_cancellable_mid,
                                 op_id, j_src.get(), j_dst.get(), j_wifi)
            : env->CallIntMethod(ctx->bridge_global_ref, ctx->ensure_downloaded_mid, j_src.get(),
                                 j_dst.get(), j_wifi);
    cancel_scope.finish();
    if (clear_if_exception(env)) {
        return cancel_scope.is_cancelled() ? kMlKitCBridgeCancelled : kMlKitCBridgeError;
    }
    if (rc == kMlKitCBridgeCancelled || cancel_scope.is_cancelled()) {
        return kMlKitCBridgeCancelled;
    }
    return static_cast<int>(rc);
}

int jni_ensure_downloaded(void* user_data, const char* source_lang, const char* target_lang,
                          bool require_wifi) {
    return jni_ensure_downloaded_impl(user_data, source_lang, target_lang, require_wifi, nullptr);
}

int jni_ensure_downloaded_cancellable(void* user_data, const char* source_lang,
                                      const char* target_lang, bool require_wifi,
                                      const MlKitCancelToken* cancel) {
    return jni_ensure_downloaded_impl(user_data, source_lang, target_lang, require_wifi, cancel);
}

int jni_translate_impl(void* user_data, const char* source_lang, const char* target_lang,
                       const char* text, std::size_t text_len, char* out_buf, std::size_t out_cap,
                       std::size_t* out_written, const MlKitOutputSink* sink,
                       const MlKitCancelToken* cancel) {
    auto* ctx = static_cast<AndroidMlKitContext*>(user_data);
    const bool use_sink = (sink != nullptr);
    if (!ctx || !is_ascii_lang_tag(source_lang) || !is_ascii_lang_tag(target_lang) ||
        (text_len > 0 && !text) || (use_sink ? !sink->write : !out_written)) {
        return kMlKitCBridgeError;
    }
    if (cancel && cancel->is_cancelled && cancel->is_cancelled(cancel->ctx)) {
        return kMlKitCBridgeCancelled;
    }
    if (text_len == 0) {
        if (use_sink) {
            return sink->write(sink->ctx, "", 0) ? kMlKitCBridgeOk : kMlKitCBridgeError;
        }
        *out_written = 0;
        if (!out_buf || out_cap == 0) {
            return kMlKitCBridgeBufferTooSmall;
        }
        out_buf[0] = '\0';
        return kMlKitCBridgeOk;
    }
    if (text_len > static_cast<std::size_t>(std::numeric_limits<jsize>::max())) {
        return kMlKitCBridgeError;
    }

    JniEnvScope scope(ctx->jvm);
    if (!scope) {
        return kMlKitCBridgeError;
    }
    JNIEnv* env = scope.get();
    if (has_pending_exception(env)) {
        return kMlKitCBridgeError;
    }

    LocalRef<jstring> j_src(env, env->NewStringUTF(source_lang));
    if (clear_if_exception(env) || !j_src) {
        return kMlKitCBridgeError;
    }
    LocalRef<jstring> j_dst(env, env->NewStringUTF(target_lang));
    if (clear_if_exception(env) || !j_dst) {
        return kMlKitCBridgeError;
    }
    LocalRef<jbyteArray> j_input(env, env->NewByteArray(static_cast<jsize>(text_len)));
    if (clear_if_exception(env) || !j_input) {
        return kMlKitCBridgeError;
    }

    // Pass raw UTF-8 bytes via byte[] rather than NewStringUTF to avoid JNI Modified UTF-8
    // corruption on 4-byte supplementary characters (emoji, symbols, rare CJK).
    env->SetByteArrayRegion(j_input.get(), 0, static_cast<jsize>(text_len),
                            reinterpret_cast<const jbyte*>(text));
    if (clear_if_exception(env)) {
        return kMlKitCBridgeError;
    }

    const bool use_cancellable = cancel != nullptr &&
                                 ctx->translate_utf8_cancellable_mid != nullptr &&
                                 ctx->cancel_operation_mid != nullptr;
    const jlong op_id = use_cancellable ? allocate_op_id(ctx) : 0;
    JniCancelScope cancel_scope(ctx, op_id, use_cancellable ? cancel : nullptr);
    if (!cancel_scope.arm_unless_cancelled()) {
        return kMlKitCBridgeCancelled;
    }

    jobject raw_out =
        use_cancellable
            ? env->CallObjectMethod(ctx->bridge_global_ref, ctx->translate_utf8_cancellable_mid,
                                    op_id, j_src.get(), j_dst.get(), j_input.get())
            : env->CallObjectMethod(ctx->bridge_global_ref, ctx->translate_utf8_mid, j_src.get(),
                                    j_dst.get(), j_input.get());
    cancel_scope.finish();
    LocalRef<jbyteArray> j_output(env, static_cast<jbyteArray>(raw_out));
    if (clear_if_exception(env) || !j_output) {
        return cancel_scope.is_cancelled() ? kMlKitCBridgeCancelled : kMlKitCBridgeError;
    }
    if (cancel_scope.is_cancelled()) {
        return kMlKitCBridgeCancelled;
    }

    const jsize out_len_signed = env->GetArrayLength(j_output.get());
    if (clear_if_exception(env) || out_len_signed < 0) {
        return kMlKitCBridgeError;
    }
    const auto out_len = static_cast<std::size_t>(out_len_signed);
    if (use_sink) {
        constexpr std::size_t kMaxSinkOutputBytes = 16U * 1024U * 1024U;
        if (out_len == 0) {
            return sink->write(sink->ctx, "", 0) ? kMlKitCBridgeOk : kMlKitCBridgeError;
        }
        if (out_len > kMaxSinkOutputBytes) {
            return kMlKitCBridgeError;
        }
        try {
            std::string tmp(out_len, '\0');
            env->GetByteArrayRegion(j_output.get(), 0, out_len_signed,
                                    reinterpret_cast<jbyte*>(tmp.data()));
            if (clear_if_exception(env)) {
                return kMlKitCBridgeError;
            }
            return sink->write(sink->ctx, tmp.data(), out_len) ? kMlKitCBridgeOk
                                                               : kMlKitCBridgeError;
        } catch (...) {
            return kMlKitCBridgeError;
        }
    }

    *out_written = out_len;
    if (!out_buf || out_cap <= out_len) {
        return kMlKitCBridgeBufferTooSmall;
    }
    if (out_len > 0) {
        env->GetByteArrayRegion(j_output.get(), 0, out_len_signed,
                                reinterpret_cast<jbyte*>(out_buf));
        if (clear_if_exception(env)) {
            return kMlKitCBridgeError;
        }
    }
    out_buf[out_len] = '\0';
    return kMlKitCBridgeOk;
}

int jni_translate(void* user_data, const char* source_lang, const char* target_lang,
                  const char* text, std::size_t text_len, char* out_buf, std::size_t out_cap,
                  std::size_t* out_written) {
    return jni_translate_impl(user_data, source_lang, target_lang, text, text_len, out_buf, out_cap,
                              out_written, nullptr, nullptr);
}

int jni_translate_cancellable(void* user_data, const char* source_lang, const char* target_lang,
                              const char* text, std::size_t text_len, char* out_buf,
                              std::size_t out_cap, std::size_t* out_written,
                              const MlKitCancelToken* cancel) {
    return jni_translate_impl(user_data, source_lang, target_lang, text, text_len, out_buf, out_cap,
                              out_written, nullptr, cancel);
}

int jni_translate_to_sink(void* user_data, const char* source_lang, const char* target_lang,
                          const char* text, std::size_t text_len, const MlKitOutputSink* sink,
                          const MlKitCancelToken* cancel) {
    return jni_translate_impl(user_data, source_lang, target_lang, text, text_len, nullptr, 0,
                              nullptr, sink, cancel);
}

void jni_destroy(void* user_data) {
    auto* ctx = static_cast<AndroidMlKitContext*>(user_data);
    if (!ctx) {
        return;
    }
    {
        JniEnvScope scope(ctx->jvm);
        if (scope && ctx->bridge_global_ref) {
            JNIEnv* env = scope.get();
            if (ctx->close_mid && !has_pending_exception(env)) {
                env->CallVoidMethod(ctx->bridge_global_ref, ctx->close_mid);
                clear_if_exception(env);
            }
            // DeleteGlobalRef is JNI-spec safe even with a pending exception on `env`.
            env->DeleteGlobalRef(ctx->bridge_global_ref);
        }
    }
    delete ctx;
}

}  // namespace

Result<MlKitCBridgeVtable> make_android_mlkit_c_bridge_vtable(JavaVM* jvm, jobject kotlin_bridge) {
    if (!jvm || !kotlin_bridge) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Android ML Kit JNI bridge requires non-null JavaVM and jobject",
                                "google_mlkit"};
    }

    JniEnvScope scope(jvm);
    if (!scope) {
        return TranslationError{TranslationErrorCode::engine_unavailable,
                                "Failed to obtain JNIEnv for current thread", "google_mlkit"};
    }
    JNIEnv* env = scope.get();
    if (has_pending_exception(env)) {
        return TranslationError{TranslationErrorCode::engine_unavailable,
                                "Cannot initialize ML Kit bridge with a pending JNI exception",
                                "google_mlkit"};
    }

    LocalRef<jclass> clazz(env, env->GetObjectClass(kotlin_bridge));
    if (clear_if_exception(env) || !clazz) {
        return TranslationError{TranslationErrorCode::engine_unavailable,
                                "Failed to resolve Java class for Android ML Kit bridge",
                                "google_mlkit"};
    }

    auto resolve_method = [&](const char* name, const char* sig) -> jmethodID {
        jmethodID mid = env->GetMethodID(clazz.get(), name, sig);
        if (clear_if_exception(env)) {
            return nullptr;
        }
        return mid;
    };

    const jmethodID supports_mid = resolve_method("supportsLanguage", "(Ljava/lang/String;)Z");
    const jmethodID status_mid =
        resolve_method("modelStatus", "(Ljava/lang/String;Ljava/lang/String;)I");
    const jmethodID download_mid =
        resolve_method("ensureDownloaded", "(Ljava/lang/String;Ljava/lang/String;Z)I");
    const jmethodID translate_mid =
        resolve_method("translateUtf8", "(Ljava/lang/String;Ljava/lang/String;[B)[B");
    const jmethodID close_mid = resolve_method("close", "()V");

    if (!supports_mid || !status_mid || !download_mid || !translate_mid || !close_mid) {
        return TranslationError{
            TranslationErrorCode::engine_unavailable,
            "Android ML Kit bridge object is missing required BreezlyMlKitBridge methods "
            "(check ProGuard/R8 keep rules)",
            "google_mlkit",
        };
    }

    // Optional cooperative cancellation entry points (falls back gracefully on older bridges).
    const jmethodID download_cancel_mid =
        resolve_method("ensureDownloadedCancellable", "(JLjava/lang/String;Ljava/lang/String;Z)I");
    const jmethodID translate_cancel_mid =
        resolve_method("translateUtf8Cancellable", "(JLjava/lang/String;Ljava/lang/String;[B)[B");
    const jmethodID cancel_op_mid = resolve_method("cancelOperation", "(J)V");

    jobject global_ref = env->NewGlobalRef(kotlin_bridge);
    if (clear_if_exception(env) || !global_ref) {
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "Failed to create JNI global reference for ML Kit bridge",
                                "google_mlkit"};
    }

    std::unique_ptr<AndroidMlKitContext> ctx(new (std::nothrow) AndroidMlKitContext{});
    if (!ctx) {
        env->DeleteGlobalRef(global_ref);
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "Failed to allocate Android ML Kit JNI bridge context",
                                "google_mlkit"};
    }
    ctx->jvm = jvm;
    ctx->bridge_global_ref = global_ref;
    ctx->supports_language_mid = supports_mid;
    ctx->model_status_mid = status_mid;
    ctx->ensure_downloaded_mid = download_mid;
    ctx->translate_utf8_mid = translate_mid;
    ctx->close_mid = close_mid;
    ctx->ensure_downloaded_cancellable_mid = download_cancel_mid;
    ctx->translate_utf8_cancellable_mid = translate_cancel_mid;
    ctx->cancel_operation_mid = cancel_op_mid;

    MlKitCBridgeVtable vtable{};
    vtable.supports_language = &jni_supports_language;
    vtable.model_status = &jni_model_status;
    vtable.ensure_downloaded = &jni_ensure_downloaded;
    vtable.translate = &jni_translate;
    vtable.destroy_user_data = &jni_destroy;
    if (download_cancel_mid && cancel_op_mid) {
        vtable.ensure_downloaded_cancellable = &jni_ensure_downloaded_cancellable;
    }
    if (translate_cancel_mid && cancel_op_mid) {
        vtable.translate_cancellable = &jni_translate_cancellable;
    }
    vtable.translate_to_sink = &jni_translate_to_sink;
    vtable.user_data = ctx.release();
    return vtable;
}

Result<std::shared_ptr<IMlKitPlatformBridge>> make_android_mlkit_bridge(JavaVM* jvm,
                                                                        jobject kotlin_bridge) {
    auto vtable_res = make_android_mlkit_c_bridge_vtable(jvm, kotlin_bridge);
    if (!vtable_res) {
        return std::move(vtable_res).error();
    }
    MlKitCBridgeVtable vtable = vtable_res.value();
    auto bridge = make_c_mlkit_bridge(vtable);
    if (!bridge) {
        if (vtable.destroy_user_data && vtable.user_data) {
            vtable.destroy_user_data(vtable.user_data);
        }
        return std::move(bridge).error();
    }
    return bridge;
}

}  // namespace breezly::engines
