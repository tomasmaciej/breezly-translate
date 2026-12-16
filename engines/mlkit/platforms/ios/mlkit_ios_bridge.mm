#include "breezly/engines/mlkit/mlkit_ios_bridge.hpp"

#if !__has_feature(objc_arc)
#error "mlkit_ios_bridge.mm must be compiled with Automatic Reference Counting (-fobjc-arc)"
#endif

#import <Foundation/Foundation.h>
#import <MLKitCommon/MLKitCommon.h>
#import <MLKitTranslate/MLKitTranslate.h>

#include <cstddef>
#include <cstring>
#include <list>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>

namespace breezly::engines {
namespace {

constexpr int kStatusDownloaded = 0;
constexpr int kStatusNotDownloaded = 1;
constexpr int kStatusDownloading = 2;
constexpr int kStatusUnavailable = 3;
constexpr int kStatusError = -1;

std::string ns_string_to_utf8(NSString* str) {
    if (!str) {
        return {};
    }
    const char* raw = str.UTF8String;
    return raw ? std::string(raw) : std::string{};
}

// Resolves a Breezly BCP-47 tag (e.g. "en", "pl", "zh-Hant") against MLKTranslateAllLanguages().
// Falls back to lowercase and primary language subtag when ML Kit does not distinguish scripts.
MLKTranslateLanguage resolve_mlkit_language(const char* raw_code) {
    if (!raw_code || raw_code[0] == '\0') {
        return nil;
    }
    NSString* tag = [NSString stringWithUTF8String:raw_code];
    if (!tag) {
        return nil;
    }
    NSSet<MLKTranslateLanguage>* all = MLKTranslateAllLanguages();
    MLKTranslateLanguage exact = [all member:tag];
    if (exact != nil) {
        return exact;
    }
    NSString* lower = [tag lowercaseString];
    MLKTranslateLanguage lower_match = [all member:lower];
    if (lower_match != nil) {
        return lower_match;
    }
    const NSRange dash = [lower rangeOfString:@"-"];
    if (dash.location != NSNotFound && dash.location > 0) {
        NSString* base = [lower substringToIndex:dash.location];
        return [all member:base];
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

struct IosMlKitContext {
    explicit IosMlKitContext(IosMlKitBridgeConfig cfg) : config(cfg) {}

    IosMlKitBridgeConfig config;
    std::mutex mutex;
    // Per-language active download ref-counts (ML Kit downloads models per non-English language).
    std::unordered_map<std::string, std::size_t> active_downloads;

    // Bounded LRU cache of MLKTranslator instances keyed by "src->dst".
    // Under ARC, callers receive a strong local reference so eviction never destroys an
    // MLKTranslator while an async translate/download call is in flight.
    using LruEntry = std::pair<std::string, __strong MLKTranslator*>;
    std::list<LruEntry> lru_list;
    std::unordered_map<std::string, std::list<LruEntry>::iterator> lru_index;

    void adjust_download_count_locked(MLKTranslateLanguage lang, int delta) {
        if ([lang isEqualToString:MLKTranslateLanguageEnglish]) {
            return;
        }
        const std::string key = ns_string_to_utf8(lang);
        if (delta > 0) {
            active_downloads[key] += static_cast<std::size_t>(delta);
        } else if (delta < 0) {
            auto it = active_downloads.find(key);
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

    bool is_lang_downloading_locked(MLKTranslateLanguage lang) const {
        if ([lang isEqualToString:MLKTranslateLanguageEnglish]) {
            return false;
        }
        const auto it = active_downloads.find(ns_string_to_utf8(lang));
        return it != active_downloads.end() && it->second > 0;
    }

    MLKTranslator* get_or_create_translator(MLKTranslateLanguage src, MLKTranslateLanguage dst) {
        const std::string key = ns_string_to_utf8(src) + "->" + ns_string_to_utf8(dst);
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
        lru_index[key] = lru_list.begin();
        const std::size_t cap =
            config.max_cached_translators > 0 ? config.max_cached_translators : 1;
        while (lru_list.size() > cap) {
            lru_index.erase(lru_list.back().first);
            lru_list.pop_back();
        }
        return translator;
    }
};

bool ios_supports_language(void*, const char* lang_code) {
    @autoreleasepool {
        return resolve_mlkit_language(lang_code) != nil;
    }
}

int ios_model_status(void* user_data, const char* source_lang, const char* target_lang) {
    auto* ctx = static_cast<IosMlKitContext*>(user_data);
    if (!ctx || !source_lang || !target_lang) {
        return kStatusError;
    }
    @autoreleasepool {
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
        std::lock_guard lock(ctx->mutex);
        const bool src_busy = !src_ready && ctx->is_lang_downloading_locked(src);
        const bool dst_busy = !dst_ready && ctx->is_lang_downloading_locked(dst);
        return (src_busy || dst_busy) ? kStatusDownloading : kStatusNotDownloaded;
    }
}

int ios_ensure_downloaded(void* user_data, const char* source_lang, const char* target_lang,
                          bool require_wifi) {
    auto* ctx = static_cast<IosMlKitContext*>(user_data);
    if (!ctx || !source_lang || !target_lang) {
        return kStatusError;
    }
    @autoreleasepool {
        // ML Kit iOS delivers completion blocks on the main queue; blocking on main would deadlock.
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

        {
            std::lock_guard lock(ctx->mutex);
            ctx->adjust_download_count_locked(src, +1);
            ctx->adjust_download_count_locked(dst, +1);
        }
        struct ActiveDownloadGuard {
            IosMlKitContext* c;
            __strong MLKTranslateLanguage s;
            __strong MLKTranslateLanguage d;
            ~ActiveDownloadGuard() {
                std::lock_guard lock(c->mutex);
                c->adjust_download_count_locked(s, -1);
                c->adjust_download_count_locked(d, -1);
            }
        } guard{ctx, src, dst};

        // Heap-allocated state prevents use-after-free if the completion block fires after timeout.
        // We only read `state->succeeded` when `wait_rc == 0` (after semaphore happens-before).
        struct DownloadState {
            bool succeeded = false;
        };
        auto state = std::make_shared<DownloadState>();
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);

        MLKModelDownloadConditions* conditions = [[MLKModelDownloadConditions alloc]
            initWithAllowsCellularAccess:(require_wifi ? NO : YES)
             allowsBackgroundDownloading:(ctx->config.allow_background_downloading ? YES : NO)];

        [translator downloadModelIfNeededWithConditions:conditions
                                             completion:^(NSError* _Nullable error) {
                                                 state->succeeded = (error == nil);
                                                 dispatch_semaphore_signal(sem);
                                             }];

        const int64_t timeout_ns =
            static_cast<int64_t>(ctx->config.download_timeout_seconds) * NSEC_PER_SEC;
        const long wait_rc =
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, timeout_ns));
        if (wait_rc != 0 || !state->succeeded) {
            return kStatusError;
        }
        return 0;
    }
}

int ios_translate(void* user_data, const char* source_lang, const char* target_lang,
                  const char* text, std::size_t text_len, char* out_buf, std::size_t out_cap,
                  std::size_t* out_written) {
    auto* ctx = static_cast<IosMlKitContext*>(user_data);
    if (!ctx || !source_lang || !target_lang || !out_written || (text_len > 0 && !text)) {
        return kStatusError;
    }
    if (text_len == 0) {
        *out_written = 0;
        if (!out_buf || out_cap == 0) {
            return -2;
        }
        out_buf[0] = '\0';
        return 0;
    }

    @autoreleasepool {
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

        // Heap-allocated state prevents use-after-free if the completion block fires after timeout.
        // We only read `state` fields when `wait_rc == 0` (after semaphore happens-before).
        struct TranslateState {
            bool succeeded = false;
            std::string utf8_result;
        };
        auto state = std::make_shared<TranslateState>();
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);

        [translator translateText:input
                       completion:^(NSString* _Nullable translated, NSError* _Nullable error) {
                           if (error == nil && translated != nil) {
                               NSData* utf8 = [translated dataUsingEncoding:NSUTF8StringEncoding];
                               if (utf8 != nil) {
                                   if (utf8.length > 0 && utf8.bytes != nullptr) {
                                       state->utf8_result.assign(
                                           static_cast<const char*>(utf8.bytes), utf8.length);
                                   }
                                   state->succeeded = true;
                               }
                           }
                           dispatch_semaphore_signal(sem);
                       }];

        const int64_t timeout_ns =
            static_cast<int64_t>(ctx->config.translate_timeout_seconds) * NSEC_PER_SEC;
        const long wait_rc =
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, timeout_ns));
        if (wait_rc != 0 || !state->succeeded) {
            return kStatusError;
        }

        const std::size_t out_len = state->utf8_result.size();
        *out_written = out_len;
        if (!out_buf || out_cap <= out_len) {
            return -2;
        }
        if (out_len > 0) {
            std::memcpy(out_buf, state->utf8_result.data(), out_len);
        }
        out_buf[out_len] = '\0';
        return 0;
    }
}

void ios_destroy(void* user_data) {
    @autoreleasepool {
        delete static_cast<IosMlKitContext*>(user_data);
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

    std::unique_ptr<IosMlKitContext> ctx(new (std::nothrow) IosMlKitContext(config));
    if (!ctx) {
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "Failed to allocate iOS ML Kit bridge context", "google_mlkit"};
    }

    MlKitCBridgeVtable vtable{};
    vtable.supports_language = &ios_supports_language;
    vtable.model_status = &ios_model_status;
    vtable.ensure_downloaded = &ios_ensure_downloaded;
    vtable.translate = &ios_translate;
    vtable.destroy_user_data = &ios_destroy;
    vtable.user_data = ctx.release();
    return vtable;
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
