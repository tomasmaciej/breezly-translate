#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "breezly.h"
#include "breezly/cache/translation_cache.hpp"
#include "breezly/engine/translation_engine.hpp"
#include "breezly/translator.hpp"

struct bt_engine {
    std::shared_ptr<breezly::ITranslationEngine> impl;
};

struct bt_glossary {
    std::shared_ptr<breezly::Glossary> impl;
};

struct bt_cache {
    std::shared_ptr<breezly::TranslationCache> impl;
};

struct bt_translator {
    breezly::Translator impl;
    breezly::TranslatorConfig config;
};

struct bt_session {
    breezly::TranslationSession impl;
};

struct bt_stream {
    breezly::TranslationStream impl;
};

struct bt_cancel_token {
    std::stop_source source;
};

namespace {

using namespace breezly;

char* dup_string(std::string_view sv) {
    char* copy = static_cast<char*>(std::malloc(sv.size() + 1));
    if (!copy) {
        return nullptr;
    }
    if (!sv.empty()) {
        std::memcpy(copy, sv.data(), sv.size());
    }
    copy[sv.size()] = '\0';
    return copy;
}

bt_status_t to_c_status(TranslationErrorCode code) noexcept {
    switch (code) {
        case TranslationErrorCode::invalid_argument:
            return BT_ERR_INVALID_ARGUMENT;
        case TranslationErrorCode::invalid_utf8:
            return BT_ERR_INVALID_UTF8;
        case TranslationErrorCode::unsupported_language:
            return BT_ERR_UNSUPPORTED_LANGUAGE;
        case TranslationErrorCode::unsupported_language_pair:
            return BT_ERR_UNSUPPORTED_LANGUAGE_PAIR;
        case TranslationErrorCode::engine_unavailable:
            return BT_ERR_ENGINE_UNAVAILABLE;
        case TranslationErrorCode::model_not_found:
            return BT_ERR_MODEL_NOT_FOUND;
        case TranslationErrorCode::model_load_failed:
            return BT_ERR_MODEL_LOAD_FAILED;
        case TranslationErrorCode::insufficient_memory:
            return BT_ERR_INSUFFICIENT_MEMORY;
        case TranslationErrorCode::resource_busy:
            return BT_ERR_RESOURCE_BUSY;
        case TranslationErrorCode::input_too_large:
            return BT_ERR_INPUT_TOO_LARGE;
        case TranslationErrorCode::translation_failed:
            return BT_ERR_TRANSLATION_FAILED;
        case TranslationErrorCode::placeholder_corrupted:
            return BT_ERR_PLACEHOLDER_CORRUPTED;
        case TranslationErrorCode::invalid_stream_state:
            return BT_ERR_INVALID_STREAM_STATE;
        case TranslationErrorCode::cancelled:
            return BT_ERR_CANCELLED;
        case TranslationErrorCode::internal_error:
            return BT_ERR_INTERNAL_ERROR;
    }
    return BT_ERR_INTERNAL_ERROR;
}

TranslationErrorCode from_c_status(bt_status_t status) noexcept {
    switch (status) {
        case BT_ERR_INVALID_ARGUMENT:
            return TranslationErrorCode::invalid_argument;
        case BT_ERR_INVALID_UTF8:
            return TranslationErrorCode::invalid_utf8;
        case BT_ERR_UNSUPPORTED_LANGUAGE:
            return TranslationErrorCode::unsupported_language;
        case BT_ERR_UNSUPPORTED_LANGUAGE_PAIR:
            return TranslationErrorCode::unsupported_language_pair;
        case BT_ERR_ENGINE_UNAVAILABLE:
            return TranslationErrorCode::engine_unavailable;
        case BT_ERR_MODEL_NOT_FOUND:
            return TranslationErrorCode::model_not_found;
        case BT_ERR_MODEL_LOAD_FAILED:
            return TranslationErrorCode::model_load_failed;
        case BT_ERR_INSUFFICIENT_MEMORY:
            return TranslationErrorCode::insufficient_memory;
        case BT_ERR_RESOURCE_BUSY:
            return TranslationErrorCode::resource_busy;
        case BT_ERR_INPUT_TOO_LARGE:
            return TranslationErrorCode::input_too_large;
        case BT_ERR_TRANSLATION_FAILED:
            return TranslationErrorCode::translation_failed;
        case BT_ERR_PLACEHOLDER_CORRUPTED:
            return TranslationErrorCode::placeholder_corrupted;
        case BT_ERR_INVALID_STREAM_STATE:
            return TranslationErrorCode::invalid_stream_state;
        case BT_ERR_CANCELLED:
            return TranslationErrorCode::cancelled;
        case BT_OK:
        case BT_ERR_INTERNAL_ERROR:
            return TranslationErrorCode::internal_error;
    }
    return TranslationErrorCode::internal_error;
}

void init_error_if_present(bt_error_t* out_error) noexcept {
    if (out_error) {
        out_error->status = BT_OK;
        out_error->message = nullptr;
        out_error->engine_id = nullptr;
    }
}

bt_status_t set_error(bt_error_t* out_error, bt_status_t status, std::string_view message,
                      std::string_view engine_id = {}) noexcept {
    if (out_error) {
        out_error->status = status;
        out_error->message = dup_string(message);
        out_error->engine_id = dup_string(engine_id);
    }
    return status;
}

bt_status_t set_error(bt_error_t* out_error, const TranslationError& err) noexcept {
    return set_error(out_error, to_c_status(err.code), err.message, err.engine_id);
}

std::stop_token get_stop_token(const bt_cancel_token_t* token) noexcept {
    return token ? token->source.get_token() : std::stop_token{};
}

bt_status_t convert_options(const bt_translation_options_t* c_opts, bool snapshot_glossary,
                            TranslationOptions& out_opts, bt_error_t* out_error) {
    out_opts = TranslationOptions{};
    if (!c_opts) {
        return BT_OK;
    }
    if (c_opts->struct_size != sizeof(bt_translation_options_t)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid bt_translation_options_t struct_size");
    }
    if (c_opts->placeholder_protection.struct_size != sizeof(bt_placeholder_options_t)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid bt_placeholder_options_t struct_size");
    }
    if (c_opts->glossary) {
        if (snapshot_glossary) {
            // Snapshot the glossary so subsequent bt_glossary_add_rule() calls cannot race with
            // active TranslationSession or TranslationStream instances.
            out_opts.glossary = std::make_shared<Glossary>(*c_opts->glossary->impl);
        } else {
            // Synchronous bt_translator_translate() shares the glossary read-only without copying
            // the Trie (breezly.h forbids concurrent mutation during translate).
            out_opts.glossary = std::shared_ptr<const Glossary>(c_opts->glossary->impl);
        }
    }
    if (c_opts->placeholder_protection.enabled) {
        const auto& c_pp = c_opts->placeholder_protection;
        if (c_pp.custom_literal_count > 0 && !c_pp.custom_literals) {
            return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                             "Null custom_literals array with non-zero custom_literal_count");
        }
        PlaceholderProtectionOptions pp;
        pp.protect_braced_variables = c_pp.protect_braced_variables;
        pp.protect_identifiers = c_pp.protect_identifiers;
        pp.protect_urls = c_pp.protect_urls;
        pp.protect_html_tags = c_pp.protect_html_tags;
        pp.protect_inline_code = c_pp.protect_inline_code;
        pp.protect_printf_tokens = c_pp.protect_printf_tokens;
        if (c_pp.custom_literal_count > 0) {
            pp.custom_literals.reserve(c_pp.custom_literal_count);
            for (std::size_t i = 0; i < c_pp.custom_literal_count; ++i) {
                if (!c_pp.custom_literals[i]) {
                    return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                                     "Null entry in custom_literals");
                }
                pp.custom_literals.emplace_back(c_pp.custom_literals[i]);
            }
        }
        out_opts.placeholder_protection = std::move(pp);
    }
    out_opts.use_cache = c_opts->use_cache;
    return BT_OK;
}

bool fill_c_result(const TranslationResult& src, bt_translation_result_t* dst) noexcept {
    std::memset(dst, 0, sizeof(*dst));
    dst->text = dup_string(src.text);
    dst->text_len = src.text.size();
    dst->source_language = dup_string(src.languages.source);
    dst->target_language = dup_string(src.languages.target);
    dst->engine_id = dup_string(src.engine_id);
    dst->model_id = dup_string(src.model_id);
    dst->model_version = dup_string(src.model_version);
    dst->from_cache = src.from_cache;
    if (!dst->text || !dst->source_language || !dst->target_language || !dst->engine_id ||
        !dst->model_id || !dst->model_version) {
        bt_translation_result_free(dst);
        return false;
    }
    return true;
}

bool fill_c_result_list(const std::vector<TranslationResult>& src,
                        bt_translation_result_list_t* dst) noexcept {
    dst->items = nullptr;
    dst->count = 0;
    if (src.empty()) {
        return true;
    }
    auto* items = static_cast<bt_translation_result_t*>(
        std::calloc(src.size(), sizeof(bt_translation_result_t)));
    if (!items) {
        return false;
    }
    for (std::size_t i = 0; i < src.size(); ++i) {
        if (!fill_c_result(src[i], &items[i])) {
            for (std::size_t j = 0; j < i; ++j) {
                bt_translation_result_free(&items[j]);
            }
            std::free(items);
            return false;
        }
    }
    dst->items = items;
    dst->count = src.size();
    return true;
}

struct CallbackEngineState {
    std::string engine_id;
    std::string model_version;
    std::optional<std::size_t> max_input_bytes;
    bt_engine_supports_fn supports = nullptr;
    bt_engine_translate_fn translate = nullptr;
    bt_engine_destroy_fn destroy_user_data = nullptr;
    void* user_data = nullptr;

    ~CallbackEngineState() {
        if (destroy_user_data) {
            destroy_user_data(user_data);
        }
    }
};

class CallbackModel final : public ITranslationModel {
   public:
    explicit CallbackModel(std::shared_ptr<CallbackEngineState> state) : state_(std::move(state)) {}

    Result<EngineTranslationResult> translate(const EngineTranslationRequest& request,
                                              std::stop_token stop) override {
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                    state_->engine_id};
        }
        constexpr std::size_t kMaxCallbackOutputBytes = 16 * 1024 * 1024;
        std::size_t capacity = 256;
        if (request.text.size() <= (kMaxCallbackOutputBytes - 64) / 4) {
            capacity = std::max<std::size_t>(256, request.text.size() * 4 + 64);
        } else {
            capacity = kMaxCallbackOutputBytes + 1;
        }
        std::string buffer(capacity, '\0');
        std::size_t written = 0;

        bt_status_t status =
            state_->translate(state_->user_data, request.text.data(), request.text.size(),
                              request.languages.source.c_str(), request.languages.target.c_str(),
                              buffer.data(), buffer.size(), &written);

        if (status == BT_ERR_INSUFFICIENT_MEMORY && written >= buffer.size()) {
            if (stop.stop_requested()) {
                return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                        state_->engine_id};
            }
            if (written > kMaxCallbackOutputBytes) {
                return TranslationError{TranslationErrorCode::translation_failed,
                                        "C callback engine requested output exceeding safety limit",
                                        state_->engine_id};
            }
            buffer.resize(written + 1, '\0');
            std::size_t retry_written = 0;
            status = state_->translate(state_->user_data, request.text.data(), request.text.size(),
                                       request.languages.source.c_str(),
                                       request.languages.target.c_str(), buffer.data(),
                                       buffer.size(), &retry_written);
            written = retry_written;
        }

        if (status != BT_OK) {
            return TranslationError{from_c_status(status), "C callback engine returned error",
                                    state_->engine_id};
        }
        if (written >= buffer.size()) {
            return TranslationError{TranslationErrorCode::internal_error,
                                    "C callback engine reported invalid output length",
                                    state_->engine_id};
        }
        buffer.resize(written);
        return EngineTranslationResult{std::move(buffer)};
    }

   private:
    std::shared_ptr<CallbackEngineState> state_;
};

class CallbackEngine final : public ITranslationEngine {
   public:
    explicit CallbackEngine(std::shared_ptr<CallbackEngineState> state)
        : state_(std::move(state)) {}

    EngineDescriptor descriptor() const override {
        return {state_->engine_id};
    }

    bool supports(const LanguagePair& languages) const override {
        return state_->supports(state_->user_data, languages.source.c_str(),
                                languages.target.c_str());
    }

    Result<ModelDescriptor> resolve_model(const LanguagePair& languages) const override {
        if (!supports(languages)) {
            return TranslationError{TranslationErrorCode::unsupported_language_pair,
                                    "Engine does not support pair", state_->engine_id};
        }
        ModelDescriptor desc;
        desc.model_id = languages.source + "-" + languages.target;
        desc.engine_id = state_->engine_id;
        desc.version = state_->model_version;
        desc.supported_pairs = {languages};
        desc.max_input_bytes = state_->max_input_bytes;
        return desc;
    }

    Result<std::unique_ptr<ITranslationModel>> load_model(const ModelDescriptor&,
                                                          std::stop_token stop) override {
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                    state_->engine_id};
        }
        return std::unique_ptr<ITranslationModel>(std::make_unique<CallbackModel>(state_));
    }

   private:
    std::shared_ptr<CallbackEngineState> state_;
};

}  // namespace

extern "C" {

#define BT_STR_IMPL(x) #x
#define BT_STR(x) BT_STR_IMPL(x)
const char* bt_version_string(void) {
    return BT_STR(BT_VERSION_MAJOR) "." BT_STR(BT_VERSION_MINOR) "." BT_STR(BT_VERSION_PATCH);
}

bt_translator_config_t bt_translator_config_default(void) {
    const TranslatorConfig cfg{};
    return bt_translator_config_t{
        sizeof(bt_translator_config_t),
        cfg.max_input_bytes,
        cfg.max_output_bytes,
    };
}

bt_cache_config_t bt_cache_config_default(void) {
    const TranslationCacheConfig cfg{};
    return bt_cache_config_t{
        sizeof(bt_cache_config_t),
        cfg.max_entries,
        cfg.max_bytes,
    };
}

bt_placeholder_options_t bt_placeholder_options_default(void) {
    const PlaceholderProtectionOptions opts{};
    return bt_placeholder_options_t{
        sizeof(bt_placeholder_options_t),
        false,
        opts.protect_braced_variables,
        opts.protect_identifiers,
        opts.protect_urls,
        opts.protect_html_tags,
        opts.protect_inline_code,
        opts.protect_printf_tokens,
        nullptr,
        0,
    };
}

bt_translation_options_t bt_translation_options_default(void) {
    return bt_translation_options_t{
        sizeof(bt_translation_options_t),
        nullptr,
        bt_placeholder_options_default(),
        true,
    };
}

bt_stream_options_t bt_stream_options_default(void) {
    const StreamOptions opts{};
    return bt_stream_options_t{
        sizeof(bt_stream_options_t),
        opts.max_buffer_bytes,
        bt_translation_options_default(),
        false,
    };
}

void bt_error_clear(bt_error_t* error) {
    if (!error) {
        return;
    }
    std::free(error->message);
    std::free(error->engine_id);
    error->status = BT_OK;
    error->message = nullptr;
    error->engine_id = nullptr;
}

void bt_translation_result_free(bt_translation_result_t* result) {
    if (!result) {
        return;
    }
    std::free(result->text);
    std::free(result->source_language);
    std::free(result->target_language);
    std::free(result->engine_id);
    std::free(result->model_id);
    std::free(result->model_version);
    std::memset(result, 0, sizeof(*result));
}

void bt_language_detection_result_free(bt_language_detection_result_t* result) {
    if (!result) {
        return;
    }
    std::free(result->language);
    result->language = nullptr;
    result->confidence = 0.0f;
    result->is_reliable = false;
}

bt_status_t bt_detect_language(const char* text, size_t text_len,
                               bt_language_detection_result_t* out_result, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_result) {
        std::memset(out_result, 0, sizeof(*out_result));
    }
    if (!out_result || (!text && text_len > 0)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Null argument passed to bt_detect_language");
    }
    try {
        const HeuristicLanguageDetector detector;
        const std::string_view view = text ? std::string_view(text, text_len) : std::string_view{};
        auto res = detector.detect(view);
        if (!res) {
            return set_error(out_error, res.error());
        }
        out_result->language = dup_string(res.value().language);
        if (!out_result->language) {
            return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY,
                             "Failed to allocate detected language string");
        }
        out_result->confidence = res.value().confidence;
        out_result->is_reliable = res.value().is_reliable;
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Allocation failed");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR,
                         "Unexpected error during language detection");
    }
}

void bt_translation_result_list_free(bt_translation_result_list_t* list) {
    if (!list) {
        return;
    }
    if (list->items) {
        for (std::size_t i = 0; i < list->count; ++i) {
            bt_translation_result_free(&list->items[i]);
        }
        std::free(list->items);
    }
    list->items = nullptr;
    list->count = 0;
}

bt_cancel_token_t* bt_cancel_token_create(void) {
    try {
        return new bt_cancel_token{};
    } catch (...) {
        return nullptr;
    }
}

void bt_cancel_token_cancel(bt_cancel_token_t* token) {
    if (token) {
        token->source.request_stop();
    }
}

bool bt_cancel_token_is_cancelled(const bt_cancel_token_t* token) {
    return token ? token->source.stop_requested() : false;
}

void bt_cancel_token_destroy(bt_cancel_token_t* token) {
    delete token;
}

bt_status_t bt_engine_create(const bt_engine_vtable_t* vtable, bt_engine_t** out_engine,
                             bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_engine) {
        *out_engine = nullptr;
    }
    if (!vtable || !out_engine) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid engine vtable or null output pointer");
    }
    if (vtable->struct_size != sizeof(bt_engine_vtable_t)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid bt_engine_vtable_t struct_size");
    }
    if (!vtable->engine_id || vtable->engine_id[0] == '\0' || !vtable->supports ||
        !vtable->translate) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid engine vtable or null output pointer");
    }
    try {
        auto state = std::make_shared<CallbackEngineState>();
        state->engine_id = vtable->engine_id;
        state->model_version = (vtable->model_version && vtable->model_version[0] != '\0')
                                   ? vtable->model_version
                                   : "1";
        if (vtable->max_input_bytes > 0) {
            state->max_input_bytes = vtable->max_input_bytes;
        }
        state->supports = vtable->supports;
        state->translate = vtable->translate;
        state->user_data = vtable->user_data;

        auto engine = std::make_shared<CallbackEngine>(state);
        auto* handle = new bt_engine{std::move(engine)};
        // Commit ownership of user_data only after all allocations succeed.
        state->destroy_user_data = vtable->destroy_user_data;
        *out_engine = handle;
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Failed to allocate engine");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error creating engine");
    }
}

void bt_engine_destroy(bt_engine_t* engine) {
    delete engine;
}

bt_status_t bt_glossary_create(const char* source_lang, const char* target_lang,
                               bt_glossary_t** out_glossary, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (!out_glossary) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT, "Null glossary output pointer");
    }
    *out_glossary = nullptr;
    try {
        std::shared_ptr<Glossary> glossary;
        if ((source_lang && source_lang[0] != '\0') || (target_lang && target_lang[0] != '\0')) {
            if (!source_lang || !target_lang) {
                return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                                 "Both source_lang and target_lang must be provided or both empty");
            }
            auto src = normalize_language_tag(source_lang);
            if (!src) {
                return set_error(out_error, src.error());
            }
            auto dst = normalize_language_tag(target_lang);
            if (!dst) {
                return set_error(out_error, dst.error());
            }
            glossary = std::make_shared<Glossary>(
                LanguagePair{std::move(src).value(), std::move(dst).value()});
        } else {
            glossary = std::make_shared<Glossary>();
        }
        *out_glossary = new bt_glossary{std::move(glossary)};
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Failed to allocate glossary");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error creating glossary");
    }
}

bt_status_t bt_glossary_add_rule_ex(bt_glossary_t* glossary, const char* source_term,
                                    const char* target_term, bool case_sensitive,
                                    bool match_whole_word, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (!glossary || !source_term || !target_term) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT, "Null glossary or term pointer");
    }
    try {
        auto res =
            glossary->impl->add_rule(source_term, target_term, case_sensitive, match_whole_word);
        if (!res) {
            return set_error(out_error, res.error());
        }
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Failed to add glossary rule");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error adding glossary rule");
    }
}

bt_status_t bt_glossary_add_rule(bt_glossary_t* glossary, const char* source_term,
                                 const char* target_term, bool case_sensitive,
                                 bt_error_t* out_error) {
    return bt_glossary_add_rule_ex(glossary, source_term, target_term, case_sensitive, false,
                                   out_error);
}

size_t bt_glossary_size(const bt_glossary_t* glossary) {
    return glossary ? glossary->impl->size() : 0;
}

void bt_glossary_destroy(bt_glossary_t* glossary) {
    delete glossary;
}

bt_status_t bt_cache_create(const bt_cache_config_t* config, bt_cache_t** out_cache,
                            bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (!out_cache) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT, "Null cache output pointer");
    }
    *out_cache = nullptr;
    if (config && config->struct_size != sizeof(bt_cache_config_t)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid bt_cache_config_t struct_size");
    }
    try {
        TranslationCacheConfig cpp_cfg{};
        if (config) {
            cpp_cfg.max_entries = config->max_entries;
            cpp_cfg.max_bytes = config->max_bytes;
        }
        *out_cache = new bt_cache{std::make_shared<TranslationCache>(cpp_cfg)};
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Failed to allocate cache");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error creating cache");
    }
}

void bt_cache_clear(bt_cache_t* cache) {
    if (!cache) {
        return;
    }
    try {
        cache->impl->clear();
    } catch (...) {
    }
}

bt_cache_stats_t bt_cache_stats(const bt_cache_t* cache) {
    if (!cache) {
        return bt_cache_stats_t{0, 0, 0, 0, 0};
    }
    try {
        const auto st = cache->impl->stats();
        return bt_cache_stats_t{st.entries, st.bytes, st.hits, st.misses, st.evictions};
    } catch (...) {
        return bt_cache_stats_t{0, 0, 0, 0, 0};
    }
}

void bt_cache_destroy(bt_cache_t* cache) {
    delete cache;
}

bt_status_t bt_translator_create(bt_engine_t* engine, const bt_translator_config_t* config,
                                 bt_cache_t* cache, bt_translator_t** out_translator,
                                 bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (!out_translator) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT, "Null translator output pointer");
    }
    *out_translator = nullptr;
    if (config && config->struct_size != sizeof(bt_translator_config_t)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid bt_translator_config_t struct_size");
    }
    try {
        TranslatorConfig cpp_cfg{};
        if (config) {
            cpp_cfg.max_input_bytes = config->max_input_bytes;
            cpp_cfg.max_output_bytes = config->max_output_bytes;
        }
        std::shared_ptr<ITranslationEngine> engine_ptr = engine ? engine->impl : nullptr;
        std::shared_ptr<TranslationCache> cache_ptr = cache ? cache->impl : nullptr;
        *out_translator = new bt_translator{
            Translator(std::move(engine_ptr), cpp_cfg, {}, std::move(cache_ptr)),
            cpp_cfg,
        };
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Failed to allocate translator");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error creating translator");
    }
}

bt_status_t bt_translator_translate(const bt_translator_t* translator, const char* text,
                                    size_t text_len, const char* source_lang,
                                    const char* target_lang,
                                    const bt_translation_options_t* options,
                                    const bt_cancel_token_t* cancel_token,
                                    bt_translation_result_t* out_result, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_result) {
        std::memset(out_result, 0, sizeof(*out_result));
    }
    if (!translator || !source_lang || !target_lang || !out_result || (!text && text_len > 0)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Null argument passed to bt_translator_translate");
    }
    const std::stop_token stop = get_stop_token(cancel_token);
    if (stop.stop_requested()) {
        return set_error(out_error, BT_ERR_CANCELLED, "Translation cancelled");
    }
    if (text_len > translator->config.max_input_bytes) {
        return set_error(out_error, BT_ERR_INPUT_TOO_LARGE, "Input exceeds configured byte limit");
    }
    try {
        TranslationOptions cpp_opts;
        const bt_status_t opt_status =
            convert_options(options, /*snapshot_glossary=*/false, cpp_opts, out_error);
        if (opt_status != BT_OK) {
            return opt_status;
        }
        TranslationRequest req{
            text ? std::string(text, text_len) : std::string{},
            LanguagePair{source_lang, target_lang},
            std::move(cpp_opts),
        };
        auto res = translator->impl.translate(req, stop);
        if (!res) {
            return set_error(out_error, res.error());
        }
        if (!fill_c_result(res.value(), out_result)) {
            return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY,
                             "Failed to allocate C translation result");
        }
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Allocation failed");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error during translate");
    }
}

void bt_translator_destroy(bt_translator_t* translator) {
    delete translator;
}

bt_status_t bt_session_create(const bt_translator_t* translator, const char* source_lang,
                              const char* target_lang, const bt_translation_options_t* options,
                              bt_session_t** out_session, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_session) {
        *out_session = nullptr;
    }
    if (!translator || !source_lang || !target_lang || !out_session) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Null argument passed to bt_session_create");
    }
    try {
        TranslationOptions cpp_opts;
        const bt_status_t opt_status =
            convert_options(options, /*snapshot_glossary=*/true, cpp_opts, out_error);
        if (opt_status != BT_OK) {
            return opt_status;
        }
        auto res = translator->impl.create_session(LanguagePair{source_lang, target_lang},
                                                   std::move(cpp_opts));
        if (!res) {
            return set_error(out_error, res.error());
        }
        *out_session = new bt_session{std::move(res).value()};
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Failed to allocate session");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error creating session");
    }
}

bt_status_t bt_session_translate(const bt_session_t* session, const char* text, size_t text_len,
                                 const bt_cancel_token_t* cancel_token,
                                 bt_translation_result_t* out_result, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_result) {
        std::memset(out_result, 0, sizeof(*out_result));
    }
    if (!session || !out_result || (!text && text_len > 0)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Null argument passed to bt_session_translate");
    }
    try {
        const std::string_view view = text ? std::string_view(text, text_len) : std::string_view{};
        auto res = session->impl.translate(view, get_stop_token(cancel_token));
        if (!res) {
            return set_error(out_error, res.error());
        }
        if (!fill_c_result(res.value(), out_result)) {
            return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY,
                             "Failed to allocate C translation result");
        }
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Allocation failed");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR,
                         "Unexpected error during session translate");
    }
}

void bt_session_destroy(bt_session_t* session) {
    delete session;
}

bt_status_t bt_stream_create(const bt_translator_t* translator, const char* source_lang,
                             const char* target_lang, const bt_stream_options_t* options,
                             bt_stream_t** out_stream, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_stream) {
        *out_stream = nullptr;
    }
    if (!translator || !source_lang || !target_lang || !out_stream) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Null argument passed to bt_stream_create");
    }
    if (options && options->struct_size != sizeof(bt_stream_options_t)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid bt_stream_options_t struct_size");
    }
    try {
        StreamOptions cpp_opts{};
        if (options) {
            cpp_opts.max_buffer_bytes = options->max_buffer_bytes;
            const bt_status_t opt_status =
                convert_options(&options->translation_options, /*snapshot_glossary=*/true,
                                cpp_opts.translation_options, out_error);
            if (opt_status != BT_OK) {
                return opt_status;
            }
        }
        auto res = translator->impl.create_stream(LanguagePair{source_lang, target_lang},
                                                  std::move(cpp_opts));
        if (!res) {
            return set_error(out_error, res.error());
        }
        *out_stream = new bt_stream{std::move(res).value()};
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Failed to allocate stream");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error creating stream");
    }
}

bt_status_t bt_session_create_stream(const bt_session_t* session,
                                     const bt_stream_options_t* options, bt_stream_t** out_stream,
                                     bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_stream) {
        *out_stream = nullptr;
    }
    if (!session || !out_stream) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Null argument passed to bt_session_create_stream");
    }
    if (options && options->struct_size != sizeof(bt_stream_options_t)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Invalid bt_stream_options_t struct_size");
    }
    try {
        StreamOptions cpp_opts{};
        if (options) {
            cpp_opts.max_buffer_bytes = options->max_buffer_bytes;
            const bt_status_t opt_status =
                convert_options(&options->translation_options, /*snapshot_glossary=*/true,
                                cpp_opts.translation_options, out_error);
            if (opt_status != BT_OK) {
                return opt_status;
            }
            if (options->override_use_cache) {
                cpp_opts.use_cache_override = options->translation_options.use_cache;
            }
        }
        auto res = session->impl.create_stream(std::move(cpp_opts));
        if (!res) {
            return set_error(out_error, res.error());
        }
        *out_stream = new bt_stream{std::move(res).value()};
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Failed to allocate stream");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR,
                         "Unexpected error creating session stream");
    }
}

bt_status_t bt_stream_push(bt_stream_t* stream, const char* chunk, size_t chunk_len,
                           const bt_cancel_token_t* cancel_token,
                           bt_translation_result_list_t* out_results, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_results) {
        out_results->items = nullptr;
        out_results->count = 0;
    }
    if (!stream || !out_results || (!chunk && chunk_len > 0)) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Null argument passed to bt_stream_push");
    }
    try {
        const std::string_view view =
            chunk ? std::string_view(chunk, chunk_len) : std::string_view{};
        auto res = stream->impl.push(view, get_stop_token(cancel_token));
        if (!res) {
            return set_error(out_error, res.error());
        }
        if (!fill_c_result_list(res.value(), out_results)) {
            return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY,
                             "Failed to allocate C stream result list");
        }
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Allocation failed");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error during stream push");
    }
}

bt_status_t bt_stream_finish(bt_stream_t* stream, const bt_cancel_token_t* cancel_token,
                             bt_translation_result_list_t* out_results, bt_error_t* out_error) {
    init_error_if_present(out_error);
    if (out_results) {
        out_results->items = nullptr;
        out_results->count = 0;
    }
    if (!stream || !out_results) {
        return set_error(out_error, BT_ERR_INVALID_ARGUMENT,
                         "Null argument passed to bt_stream_finish");
    }
    try {
        auto res = stream->impl.finish(get_stop_token(cancel_token));
        if (!res) {
            return set_error(out_error, res.error());
        }
        if (!fill_c_result_list(res.value(), out_results)) {
            return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY,
                             "Failed to allocate C stream result list");
        }
        return BT_OK;
    } catch (const std::bad_alloc&) {
        return set_error(out_error, BT_ERR_INSUFFICIENT_MEMORY, "Allocation failed");
    } catch (...) {
        return set_error(out_error, BT_ERR_INTERNAL_ERROR, "Unexpected error during stream finish");
    }
}

void bt_stream_cancel(bt_stream_t* stream) {
    if (stream) {
        stream->impl.cancel();
    }
}

bt_stream_state_t bt_stream_state(const bt_stream_t* stream) {
    if (!stream) {
        return BT_STREAM_FAILED;
    }
    switch (stream->impl.state()) {
        case StreamState::active:
            return BT_STREAM_ACTIVE;
        case StreamState::finished:
            return BT_STREAM_FINISHED;
        case StreamState::cancelled:
            return BT_STREAM_CANCELLED;
        case StreamState::failed:
            return BT_STREAM_FAILED;
    }
    return BT_STREAM_FAILED;
}

size_t bt_stream_buffered_bytes(const bt_stream_t* stream) {
    return stream ? stream->impl.buffered_bytes() : 0;
}

void bt_stream_destroy(bt_stream_t* stream) {
    delete stream;
}

}  // extern "C"
