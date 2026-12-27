#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>

#include "breezly/language/language_tag.hpp"
#include "breezly/result.hpp"

namespace breezly::engines {

enum class MlKitModelStatus {
    downloaded,
    not_downloaded,
    downloading,
    unavailable,
};

enum class MlKitDownloadPolicy {
    // Offline-first default: never trigger network downloads; fail with model_not_found instead.
    require_downloaded,
    download_on_demand_wifi_only,
    download_on_demand_any_network,
};

// Return codes shared across MlKitCBridgeVtable ensure_downloaded and translate callbacks.
inline constexpr int kMlKitCBridgeOk = 0;
inline constexpr int kMlKitCBridgeError = -1;
inline constexpr int kMlKitCBridgeBufferTooSmall = -2;
inline constexpr int kMlKitCBridgeCancelled = -3;

// Platform bridge contract for Google ML Kit On-Device Translation (Android JNI / iOS
// Swift/Obj-C++). Implementations must be thread-safe for status queries and model preparation.
class IMlKitPlatformBridge {
   public:
    virtual ~IMlKitPlatformBridge() = default;

    [[nodiscard]] virtual bool supports_language(std::string_view mlkit_lang_code) const = 0;
    [[nodiscard]] virtual Result<MlKitModelStatus> model_status(
        const LanguagePair& mlkit_pair) const = 0;
    [[nodiscard]] virtual Result<std::monostate> ensure_model_downloaded(
        const LanguagePair& mlkit_pair, MlKitDownloadPolicy policy, std::stop_token stop) = 0;
    [[nodiscard]] virtual Result<std::string> translate(const LanguagePair& mlkit_pair,
                                                        std::string_view text,
                                                        std::stop_token stop) = 0;
    // Optional bridge-specific canonicalization (e.g. mapping "zh-Hans" -> "zh") so
    // MlKitEngine::supports() stays consistent with model_status() and load_model().
    [[nodiscard]] virtual std::string canonicalize_language(
        std::string_view mlkit_lang_code) const {
        return std::string(mlkit_lang_code);
    }
    [[nodiscard]] virtual std::optional<std::size_t> max_input_bytes() const noexcept {
        return std::nullopt;
    }
};

// Cooperative cancellation handle propagated from std::stop_token across C/JNI/Obj-C++ bridge
// boundaries. Valid only for the duration of the bridge callback invocation receiving it.
struct MlKitCancelToken {
    // Returns true if cancellation has been requested.
    bool (*is_cancelled)(void* ctx) = nullptr;
    // Registers a one-shot callback invoked when cancellation is requested (may fire synchronously
    // on the calling thread if already cancelled). Returns an opaque handle to pass to
    // `unregister_callback`, or nullptr if cancellation cannot be observed.
    void* (*register_callback)(void* ctx, void (*on_cancel)(void* arg), void* arg) = nullptr;
    // Unregisters a previously registered callback and blocks until any in-flight `on_cancel`
    // invocation completes. Safe to call with registration == nullptr.
    void (*unregister_callback)(void* ctx, void* registration) = nullptr;
    void* ctx = nullptr;
};

// Sink callback allowing platform bridges (Android JNI / iOS Obj-C++) to deliver a complete UTF-8
// translation directly into caller-owned storage in a single inference pass.
struct MlKitOutputSink {
    // Delivers `len` UTF-8 bytes from `data`. Returns true on success, or false if the output
    // exceeds safety limits or allocation fails.
    bool (*write)(void* ctx, const char* data, size_t len) = nullptr;
    void* ctx = nullptr;
};

// C-ABI-friendly callback table for binding Android JNI or Apple Swift/Obj-C++ ML Kit SDKs
// into MlKitEngine without exposing C++ STL types across language boundaries.
struct MlKitCBridgeVtable {
    bool (*supports_language)(void* user_data, const char* lang_code) = nullptr;
    // Returns 0=downloaded, 1=not_downloaded, 2=downloading, 3=unavailable, <0=error.
    int (*model_status)(void* user_data, const char* src_lang, const char* dst_lang) = nullptr;
    // Returns 0 on success, non-zero on failure.
    int (*ensure_downloaded)(void* user_data, const char* src_lang, const char* dst_lang,
                             bool wifi_only) = nullptr;
    // Returns 0 on success, -2 when out_capacity is too small (sets *out_written to required
    // length excluding NUL), or another negative code on failure.
    int (*translate)(void* user_data, const char* src_lang, const char* dst_lang, const char* text,
                     size_t text_len, char* out_buffer, size_t out_capacity,
                     size_t* out_written) = nullptr;
    void (*destroy_user_data)(void* user_data) = nullptr;
    void* user_data = nullptr;
    std::size_t max_input_bytes = 0;  // 0 = unlimited

    // Optional cancellation-aware hooks (preferred over `ensure_downloaded` / `translate` when
    // non-null). Return `kMlKitCBridgeCancelled` (-3) when aborted due to cancellation.
    // `cancel` may be null when the caller's stop_token cannot be stopped.
    int (*ensure_downloaded_cancellable)(void* user_data, const char* src_lang,
                                         const char* dst_lang, bool wifi_only,
                                         const MlKitCancelToken* cancel) = nullptr;
    int (*translate_cancellable)(void* user_data, const char* src_lang, const char* dst_lang,
                                 const char* text, size_t text_len, char* out_buffer,
                                 size_t out_capacity, size_t* out_written,
                                 const MlKitCancelToken* cancel) = nullptr;

    // Optional single-pass translation hook delivering complete UTF-8 output directly into `sink`
    // (preferred over `translate_cancellable` and `translate` when non-null). Avoids running a
    // second ML Kit inference when output exceeds a fixed initial buffer estimate.
    int (*translate_to_sink)(void* user_data, const char* src_lang, const char* dst_lang,
                             const char* text, size_t text_len, const MlKitOutputSink* sink,
                             const MlKitCancelToken* cancel) = nullptr;
};

[[nodiscard]] Result<std::shared_ptr<IMlKitPlatformBridge>> make_c_mlkit_bridge(
    MlKitCBridgeVtable vtable);

// Maps a canonical BCP 47 tag to its ML Kit code: strips region ("en-US" -> "en"), normalizes
// legacy ISO 639-1 aliases ("iw" -> "he", "in" -> "id", "ji" -> "yi") and Simplified Chinese
// ("zh-Hans", "zh-Hans-CN") to "zh", and preserves other 4-letter ISO 15924 script subtags
// ("zh-Hant-TW" -> "zh-Hant").
[[nodiscard]] std::string to_mlkit_language_code(std::string_view canonical_bcp47_tag);

}  // namespace breezly::engines
