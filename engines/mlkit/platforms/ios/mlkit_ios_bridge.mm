#include "breezly/engines/mlkit/mlkit_ios_bridge.hpp"

#if !__has_feature(objc_arc)
#error "mlkit_ios_bridge.mm must be compiled with Automatic Reference Counting (-fobjc-arc)"
#endif

#import <Foundation/Foundation.h>
#import <MLKitCommon/MLKitCommon.h>
#import <MLKitTranslate/MLKitTranslate.h>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <list>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

namespace breezly::engines {
namespace {

constexpr int kStatusDownloaded = 0;
constexpr int kStatusNotDownloaded = 1;
constexpr int kStatusDownloading = 2;
constexpr int kStatusUnavailable = 3;
constexpr int kStatusError = kMlKitCBridgeError;
constexpr int kStatusCancelled = kMlKitCBridgeCancelled;

struct IosCancelWait {
    dispatch_semaphore_t sem = nullptr;
    std::atomic<bool> cancelled{false};
};

void ios_on_cancel(void* arg) {
    auto* wait = static_cast<IosCancelWait*>(arg);
    if (wait && !wait->cancelled.exchange(true, std::memory_order_acq_rel)) {
        dispatch_semaphore_signal(wait->sem);
    }
}

class IosCancelScope {
   public:
    IosCancelScope(dispatch_semaphore_t sem, const MlKitCancelToken* cancel) : cancel_(cancel) {
        wait_.sem = sem;
        if (cancel_ && cancel_->register_callback) {
            reg_ = cancel_->register_callback(cancel_->ctx, &ios_on_cancel, &wait_);
        }
    }

    ~IosCancelScope() {
        unregister();
    }

    void unregister() noexcept {
        if (cancel_ && cancel_->unregister_callback && reg_) {
            cancel_->unregister_callback(cancel_->ctx, reg_);
            reg_ = nullptr;
        }
    }

    [[nodiscard]] bool is_cancelled() const noexcept {
        if (wait_.cancelled.load(std::memory_order_acquire)) {
            return true;
        }
        return cancel_ && cancel_->is_cancelled && cancel_->is_cancelled(cancel_->ctx);
    }

    IosCancelScope(const IosCancelScope&) = delete;
    IosCancelScope& operator=(const IosCancelScope&) = delete;

   private:
    const MlKitCancelToken* cancel_ = nullptr;
    IosCancelWait wait_{};
    void* reg_ = nullptr;
};

std::string ns_string_to_utf8(NSString* str) {
    if (!str) {
        return {};
    }
    const char* raw = str.UTF8String;
    return raw ? std::string(raw) : std::string{};
}

// Resolves a Breezly BCP-47 tag (e.g. "en", "pl", "en-US", "zh-Hans") against
// MLKTranslateAllLanguages(). Strips region subtags (2-letter or 3-digit) and maps "zh-hans" to
// ML Kit's Simplified Chinese ("zh"), while refusing to silently downgrade distinct 4-letter
// scripts such as "zh-Hant" to Simplified Chinese.
MLKTranslateLanguage resolve_mlkit_language(const char* raw_code) {
    if (!raw_code || raw_code[0] == '\0') {
        return nil;
    }
    NSString* tag = [NSString stringWithUTF8String:raw_code];
    if (!tag) {
        return nil;
    }
    NSSet<MLKTranslateLanguage>* all = MLKTranslateAllLanguages();
    NSString* lower = [tag lowercaseString];
    auto canonicalize_legacy = [](NSString* primary) -> NSString* {
        if ([primary isEqualToString:@"iw"]) {
            return @"he";
        }
        if ([primary isEqualToString:@"in"]) {
            return @"id";
        }
        if ([primary isEqualToString:@"ji"]) {
            return @"yi";
        }
        return primary;
    };
    auto is_region_subtag = [](NSString* sub) -> bool {
        if (sub.length == 2) {
            const unichar c0 = [sub characterAtIndex:0];
            const unichar c1 = [sub characterAtIndex:1];
            return (c0 >= 'a' && c0 <= 'z') && (c1 >= 'a' && c1 <= 'z');
        }
        if (sub.length == 3) {
            const unichar c0 = [sub characterAtIndex:0];
            const unichar c1 = [sub characterAtIndex:1];
            const unichar c2 = [sub characterAtIndex:2];
            return (c0 >= '0' && c0 <= '9') && (c1 >= '0' && c1 <= '9') && (c2 >= '0' && c2 <= '9');
        }
        return false;
    };

    NSArray<NSString*>* parts = [lower componentsSeparatedByString:@"-"];
    if (parts.count == 1) {
        return [all member:canonicalize_legacy(parts[0])];
    }
    if (parts.count == 2) {
        if ([parts[0] isEqualToString:@"zh"] && [parts[1] isEqualToString:@"hans"]) {
            return [all member:MLKTranslateLanguageChinese];
        }
        if (is_region_subtag(parts[1])) {
            return [all member:canonicalize_legacy(parts[0])];
        }
    } else if (parts.count == 3 && [parts[0] isEqualToString:@"zh"] &&
               [parts[1] isEqualToString:@"hans"] && is_region_subtag(parts[2])) {
        return [all member:MLKTranslateLanguageChinese];
    }
    return nil;
}

bool is_language_downloaded(MLKTranslateLanguage lang) {
    // Per Google ML Kit iOS documentation, English is built-in and MLKTranslateRemoteModel must
    // NOT be instantiated with MLKTranslateLanguageEnglish.
    if ([lang isEqualToString:MLKTranslateLanguageEnglish]) {
        return true;
    }
    MLKTranslateRemoteModel* model =
        [MLKTranslateRemoteModel translateRemoteModelWithLanguage:lang];
    return [[MLKModelManager modelManager] isModelDownloaded:model];
}

// Shared download counter tracker kept alive by both IosMlKitContext and in-flight GCD completion
// blocks so a timed-out or cancelled download still decrements accurately even if the bridge is
// destroyed.
struct DownloadTracker {
    std::mutex mutex;
    std::unordered_map<std::string, std::size_t> active_downloads;

    void adjust(const std::string& lang_key, int delta) {
        if (lang_key.empty()) {
            return;
        }
        std::lock_guard lock(mutex);
        if (delta > 0) {
            active_downloads[lang_key] += static_cast<std::size_t>(delta);
        } else if (delta < 0) {
            auto it = active_downloads.find(lang_key);
            if (it != active_downloads.end()) {
                const auto dec = static_cast<std::size_t>(-delta);
                if (it->second <= dec) {
                    active_downloads.erase(it);
                } else {
                    it->second -= dec;
                }
            }
        }
    }

    bool is_downloading(const std::string& lang_key) {
        if (lang_key.empty()) {
            return false;
        }
        std::lock_guard lock(mutex);
        const auto it = active_downloads.find(lang_key);
        return it != active_downloads.end() && it->second > 0;
    }
};

struct IosMlKitContext {
    explicit IosMlKitContext(IosMlKitBridgeConfig cfg)
        : config(cfg), downloads(std::make_shared<DownloadTracker>()) {}

    IosMlKitBridgeConfig config;
    std::shared_ptr<DownloadTracker> downloads;
    std::mutex mutex;

    // Bounded LRU cache of MLKTranslator instances keyed by "src->dst".
    // Under ARC, callers receive a strong local reference and evicted translators are released
    // outside mutex so -dealloc never runs while holding ctx->mutex.
    using LruEntry = std::pair<std::string, __strong MLKTranslator*>;
    std::list<LruEntry> lru_list;
    std::unordered_map<std::string, std::list<LruEntry>::iterator> lru_index;

    MLKTranslator* get_or_create_translator(MLKTranslateLanguage src, MLKTranslateLanguage dst) {
        const std::string key = ns_string_to_utf8(src) + "->" + ns_string_to_utf8(dst);
        std::vector<__strong MLKTranslator*> evicted;
        MLKTranslator* result = nil;
        {
            std::lock_guard lock(mutex);
            auto it = lru_index.find(key);
            if (it != lru_index.end()) {
                lru_list.splice(lru_list.begin(), lru_list, it->second);
                return it->second->second;
            }

            MLKTranslatorOptions* options =
                [[MLKTranslatorOptions alloc] initWithSourceLanguage:src targetLanguage:dst];
            MLKTranslator* translator = [MLKTranslator translatorWithOptions:options];
            if (!translator) {
                return nil;
            }

            lru_list.emplace_front(key, translator);
            try {
                lru_index.emplace(key, lru_list.begin());
            } catch (...) {
                lru_list.pop_front();
                throw;
            }
            const std::size_t cap =
                config.max_cached_translators > 0 ? config.max_cached_translators : 1;
            while (lru_list.size() > cap) {
                evicted.push_back(lru_list.back().second);
                lru_index.erase(lru_list.back().first);
                lru_list.pop_back();
            }
            result = translator;
        }
        // Release evicted translators outside ctx->mutex.
        evicted.clear();
        return result;
    }
};

std::string non_english_download_key(MLKTranslateLanguage lang) {
    if (!lang || [lang isEqualToString:MLKTranslateLanguageEnglish]) {
        return {};
    }
    return ns_string_to_utf8(lang);
}

bool ios_supports_language(void*, const char* lang_code) {
    @autoreleasepool {
        try {
            @try {
                return resolve_mlkit_language(lang_code) != nil;
            } @catch (NSException*) {
                return false;
            }
        } catch (...) {
            return false;
        }
    }
}

int ios_model_status(void* user_data, const char* source_lang, const char* target_lang) {
    auto* ctx = static_cast<IosMlKitContext*>(user_data);
    if (!ctx || !source_lang || !target_lang) {
        return kStatusError;
    }
    @autoreleasepool {
        try {
            @try {
                MLKTranslateLanguage src = resolve_mlkit_language(source_lang);
                MLKTranslateLanguage dst = resolve_mlkit_language(target_lang);
                if (!src || !dst || [src isEqualToString:dst]) {
                    return kStatusUnavailable;
                }
                const bool src_ready = is_language_downloaded(src);
                const bool dst_ready = is_language_downloaded(dst);
                if (src_ready && dst_ready) {
                    return kStatusDownloaded;
                }
                const bool src_busy =
                    !src_ready && ctx->downloads->is_downloading(non_english_download_key(src));
                const bool dst_busy =
                    !dst_ready && ctx->downloads->is_downloading(non_english_download_key(dst));
                return (src_busy || dst_busy) ? kStatusDownloading : kStatusNotDownloaded;
            } @catch (NSException*) {
                return kStatusError;
            }
        } catch (...) {
            return kStatusError;
        }
    }
}

int ios_ensure_downloaded_impl(void* user_data, const char* source_lang, const char* target_lang,
                               bool require_wifi, const MlKitCancelToken* cancel) {
    auto* ctx = static_cast<IosMlKitContext*>(user_data);
    if (!ctx || !source_lang || !target_lang) {
        return kStatusError;
    }
    if (cancel && cancel->is_cancelled && cancel->is_cancelled(cancel->ctx)) {
        return kStatusCancelled;
    }
    @autoreleasepool {
        try {
            @try {
                // ML Kit iOS delivers completion blocks on the main queue; blocking on main would
                // deadlock.
                if ([NSThread isMainThread]) {
                    return kStatusError;
                }
                MLKTranslateLanguage src = resolve_mlkit_language(source_lang);
                MLKTranslateLanguage dst = resolve_mlkit_language(target_lang);
                if (!src || !dst || [src isEqualToString:dst]) {
                    return kStatusError;
                }
                MLKTranslator* translator = ctx->get_or_create_translator(src, dst);
                if (!translator) {
                    return kStatusError;
                }

                dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                if (!sem) {
                    return kStatusError;
                }
                IosCancelScope cancel_scope(sem, cancel);
                if (cancel_scope.is_cancelled()) {
                    return kStatusCancelled;
                }

                struct DownloadState {
                    std::shared_ptr<DownloadTracker> tracker;
                    std::string src_key;
                    std::string dst_key;
                    std::atomic<bool> src_armed{false};
                    std::atomic<bool> dst_armed{false};
                    std::atomic<bool> completed{false};
                    bool succeeded = false;

                    void arm_src() {
                        tracker->adjust(src_key, +1);
                        src_armed.store(true, std::memory_order_release);
                    }

                    void arm_dst() {
                        tracker->adjust(dst_key, +1);
                        dst_armed.store(true, std::memory_order_release);
                    }

                    void release_once() noexcept {
                        if (src_armed.exchange(false, std::memory_order_acq_rel)) {
                            try {
                                tracker->adjust(src_key, -1);
                            } catch (...) {
                            }
                        }
                        if (dst_armed.exchange(false, std::memory_order_acq_rel)) {
                            try {
                                tracker->adjust(dst_key, -1);
                            } catch (...) {
                            }
                        }
                    }

                    ~DownloadState() {
                        release_once();
                    }
                };
                auto state = std::make_shared<DownloadState>();
                state->tracker = ctx->downloads;
                state->src_key = non_english_download_key(src);
                state->dst_key = non_english_download_key(dst);
                state->arm_src();
                state->arm_dst();
                MLKModelDownloadConditions* conditions = [[MLKModelDownloadConditions alloc]
                    initWithAllowsCellularAccess:(require_wifi ? NO : YES)
                     allowsBackgroundDownloading:(ctx->config.allow_background_downloading ? YES
                                                                                           : NO)];

                MLKTranslator* strong_translator = translator;
                [translator downloadModelIfNeededWithConditions:conditions
                                                     completion:^(NSError* _Nullable error) {
                                                       (void)strong_translator;
                                                       try {
                                                           @try {
                                                               state->succeeded = (error == nil);
                                                           } @catch (NSException*) {
                                                               state->succeeded = false;
                                                           }
                                                       } catch (...) {
                                                           state->succeeded = false;
                                                       }
                                                       state->completed.store(
                                                           true, std::memory_order_release);
                                                       state->release_once();
                                                       dispatch_semaphore_signal(sem);
                                                     }];

                const int64_t timeout_ns =
                    static_cast<int64_t>(ctx->config.download_timeout_seconds) * NSEC_PER_SEC;
                const long wait_rc =
                    dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, timeout_ns));
                cancel_scope.unregister();
                if (cancel_scope.is_cancelled()) {
                    return kStatusCancelled;
                }
                if (wait_rc != 0 || !state->completed.load(std::memory_order_acquire) ||
                    !state->succeeded) {
                    return kStatusError;
                }
                return kMlKitCBridgeOk;
            } @catch (NSException*) {
                return kStatusError;
            }
        } catch (...) {
            return kStatusError;
        }
    }
}

int ios_ensure_downloaded(void* user_data, const char* source_lang, const char* target_lang,
                          bool require_wifi) {
    return ios_ensure_downloaded_impl(user_data, source_lang, target_lang, require_wifi, nullptr);
}

int ios_ensure_downloaded_cancellable(void* user_data, const char* source_lang,
                                      const char* target_lang, bool require_wifi,
                                      const MlKitCancelToken* cancel) {
    return ios_ensure_downloaded_impl(user_data, source_lang, target_lang, require_wifi, cancel);
}

int ios_translate_impl(void* user_data, const char* source_lang, const char* target_lang,
                       const char* text, std::size_t text_len, char* out_buf, std::size_t out_cap,
                       std::size_t* out_written, const MlKitOutputSink* sink,
                       const MlKitCancelToken* cancel) {
    auto* ctx = static_cast<IosMlKitContext*>(user_data);
    const bool use_sink = (sink != nullptr);
    if (!ctx || !source_lang || !target_lang || (text_len > 0 && !text) ||
        (use_sink ? !sink->write : !out_written)) {
        return kStatusError;
    }
    if (cancel && cancel->is_cancelled && cancel->is_cancelled(cancel->ctx)) {
        return kStatusCancelled;
    }
    if (text_len == 0) {
        if (use_sink) {
            return sink->write(sink->ctx, "", 0) ? kMlKitCBridgeOk : kStatusError;
        }
        *out_written = 0;
        if (!out_buf || out_cap == 0) {
            return kMlKitCBridgeBufferTooSmall;
        }
        out_buf[0] = '\0';
        return kMlKitCBridgeOk;
    }

    @autoreleasepool {
        try {
            @try {
                if ([NSThread isMainThread]) {
                    return kStatusError;
                }
                MLKTranslateLanguage src = resolve_mlkit_language(source_lang);
                MLKTranslateLanguage dst = resolve_mlkit_language(target_lang);
                if (!src || !dst || [src isEqualToString:dst]) {
                    return kStatusError;
                }
                MLKTranslator* translator = ctx->get_or_create_translator(src, dst);
                if (!translator) {
                    return kStatusError;
                }

                NSString* input = [[NSString alloc] initWithBytes:text
                                                           length:text_len
                                                         encoding:NSUTF8StringEncoding];
                if (!input) {
                    return kStatusError;
                }

                struct TranslateState {
                    std::atomic<bool> completed{false};
                    bool succeeded = false;
                    std::string utf8_result;
                };
                dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                if (!sem) {
                    return kStatusError;
                }
                IosCancelScope cancel_scope(sem, cancel);
                if (cancel_scope.is_cancelled()) {
                    return kStatusCancelled;
                }

                auto state = std::make_shared<TranslateState>();

                MLKTranslator* strong_translator = translator;
                [translator
                    translateText:input
                       completion:^(NSString* _Nullable translated, NSError* _Nullable error) {
                         (void)strong_translator;
                         try {
                             @try {
                                 if (error == nil && translated != nil) {
                                     NSData* utf8 =
                                         [translated dataUsingEncoding:NSUTF8StringEncoding];
                                     if (utf8 != nil) {
                                         if (utf8.length > 0 && utf8.bytes != nullptr) {
                                             state->utf8_result.assign(
                                                 static_cast<const char*>(utf8.bytes), utf8.length);
                                         }
                                         state->succeeded = true;
                                     }
                                 }
                             } @catch (NSException*) {
                                 state->succeeded = false;
                                 state->utf8_result.clear();
                             }
                         } catch (...) {
                             state->succeeded = false;
                             state->utf8_result.clear();
                         }
                         state->completed.store(true, std::memory_order_release);
                         dispatch_semaphore_signal(sem);
                       }];

                const int64_t timeout_ns =
                    static_cast<int64_t>(ctx->config.translate_timeout_seconds) * NSEC_PER_SEC;
                const long wait_rc =
                    dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, timeout_ns));
                cancel_scope.unregister();
                if (cancel_scope.is_cancelled()) {
                    return kStatusCancelled;
                }
                if (wait_rc != 0 || !state->completed.load(std::memory_order_acquire) ||
                    !state->succeeded) {
                    return kStatusError;
                }

                const std::size_t out_len = state->utf8_result.size();
                if (use_sink) {
                    return sink->write(sink->ctx, out_len > 0 ? state->utf8_result.data() : "",
                                       out_len)
                               ? kMlKitCBridgeOk
                               : kStatusError;
                }
                *out_written = out_len;
                if (!out_buf || out_cap <= out_len) {
                    return kMlKitCBridgeBufferTooSmall;
                }
                if (out_len > 0) {
                    std::memcpy(out_buf, state->utf8_result.data(), out_len);
                }
                out_buf[out_len] = '\0';
                return kMlKitCBridgeOk;
            } @catch (NSException*) {
                return kStatusError;
            }
        } catch (...) {
            return kStatusError;
        }
    }
}

int ios_translate(void* user_data, const char* source_lang, const char* target_lang,
                  const char* text, std::size_t text_len, char* out_buf, std::size_t out_cap,
                  std::size_t* out_written) {
    return ios_translate_impl(user_data, source_lang, target_lang, text, text_len, out_buf, out_cap,
                              out_written, nullptr, nullptr);
}

int ios_translate_cancellable(void* user_data, const char* source_lang, const char* target_lang,
                              const char* text, std::size_t text_len, char* out_buf,
                              std::size_t out_cap, std::size_t* out_written,
                              const MlKitCancelToken* cancel) {
    return ios_translate_impl(user_data, source_lang, target_lang, text, text_len, out_buf, out_cap,
                              out_written, nullptr, cancel);
}

int ios_translate_to_sink(void* user_data, const char* source_lang, const char* target_lang,
                          const char* text, std::size_t text_len, const MlKitOutputSink* sink,
                          const MlKitCancelToken* cancel) {
    return ios_translate_impl(user_data, source_lang, target_lang, text, text_len, nullptr, 0,
                              nullptr, sink, cancel);
}

void ios_destroy(void* user_data) {
    @autoreleasepool {
        try {
            delete static_cast<IosMlKitContext*>(user_data);
        } catch (...) {
        }
    }
}

}  // namespace

Result<MlKitCBridgeVtable> make_ios_mlkit_c_bridge_vtable(IosMlKitBridgeConfig config) {
    if (config.max_cached_translators == 0 || config.download_timeout_seconds == 0 ||
        config.translate_timeout_seconds == 0) {
        return TranslationError{
            TranslationErrorCode::invalid_argument,
            "IosMlKitBridgeConfig cache size and timeouts must be greater than zero",
            "google_mlkit",
        };
    }

    try {
        auto ctx = std::make_unique<IosMlKitContext>(config);
        MlKitCBridgeVtable vtable{};
        vtable.supports_language = &ios_supports_language;
        vtable.model_status = &ios_model_status;
        vtable.ensure_downloaded = &ios_ensure_downloaded;
        vtable.translate = &ios_translate;
        vtable.destroy_user_data = &ios_destroy;
        vtable.ensure_downloaded_cancellable = &ios_ensure_downloaded_cancellable;
        vtable.translate_cancellable = &ios_translate_cancellable;
        vtable.translate_to_sink = &ios_translate_to_sink;
        vtable.user_data = ctx.release();
        return vtable;
    } catch (const std::bad_alloc&) {
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "Failed to allocate iOS ML Kit bridge context", "google_mlkit"};
    } catch (...) {
        return TranslationError{TranslationErrorCode::internal_error,
                                "Unexpected error creating iOS ML Kit bridge context",
                                "google_mlkit"};
    }
}

Result<std::shared_ptr<IMlKitPlatformBridge>> make_ios_mlkit_bridge(IosMlKitBridgeConfig config) {
    auto vtable_res = make_ios_mlkit_c_bridge_vtable(config);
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
