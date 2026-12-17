#include "breezly/core/translation_pipeline.hpp"

#include <algorithm>
#include <new>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "breezly/text/utf8.hpp"

namespace breezly::detail {
namespace {

bool is_auto_language(std::string_view tag) noexcept {
    if (tag.size() != 4) {
        return false;
    }
    auto lower = [](char c) -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    return lower(tag[0]) == 'a' && lower(tag[1]) == 'u' && lower(tag[2]) == 't' &&
           lower(tag[3]) == 'o';
}

Result<std::monostate> validate_placeholder_options(const TranslationOptions& options) {
    if (options.placeholder_protection) {
        for (const auto& lit : options.placeholder_protection->custom_literals) {
            if (lit.empty()) {
                return TranslationError{TranslationErrorCode::invalid_argument,
                                        "Custom placeholder literal must not be empty",
                                        {}};
            }
            if (!is_valid_utf8(lit)) {
                return TranslationError{TranslationErrorCode::invalid_utf8,
                                        "Custom placeholder literal must be valid UTF-8",
                                        {}};
            }
        }
    }
    return std::monostate{};
}

}  // namespace

Result<std::monostate> validate_translation_options(const LanguagePair& normalized_pair,
                                                    const TranslationOptions& options,
                                                    const LanguageRegistry* registry) {
    if (options.glossary) {
        const auto& gl = options.glossary->languages();
        if (!gl.source.empty() || !gl.target.empty()) {
            auto gl_source =
                registry ? registry->resolve_tag(gl.source) : normalize_language_tag(gl.source);
            if (!gl_source) {
                return std::move(gl_source).error();
            }
            auto gl_target =
                registry ? registry->resolve_tag(gl.target) : normalize_language_tag(gl.target);
            if (!gl_target) {
                return std::move(gl_target).error();
            }
            LanguagePair normalized_glossary{std::move(gl_source).value(),
                                             std::move(gl_target).value()};
            if (normalized_glossary != normalized_pair) {
                return TranslationError{TranslationErrorCode::invalid_argument,
                                        "Glossary language pair does not match request languages",
                                        {}};
            }
        }
    }
    return validate_placeholder_options(options);
}

Result<TranslationResult> run_pipeline(const std::shared_ptr<ITranslationEngine>& engine,
                                       IModelProvider& provider, const TranslatorConfig& config,
                                       std::string_view text, const LanguagePair& languages,
                                       const TranslationOptions& options, std::stop_token stop,
                                       TranslationCache* cache, const LanguageRegistry* registry,
                                       const ILanguageDetector* detector) {
    std::string engine_id;
    const auto fail = [&](TranslationErrorCode code,
                          const char* message) -> Result<TranslationResult> {
        return TranslationError{code, message, engine_id};
    };
    const auto with_engine = [&](TranslationError err) -> Result<TranslationResult> {
        if (err.engine_id.empty()) {
            err.engine_id = engine_id;
        }
        return err;
    };
    try {
        if (stop.stop_requested()) {
            return fail(TranslationErrorCode::cancelled, "Translation cancelled");
        }
        if (text.size() > config.max_input_bytes) {
            return fail(TranslationErrorCode::input_too_large,
                        "Input exceeds configured byte limit");
        }
        if (!is_valid_utf8(text)) {
            return fail(TranslationErrorCode::invalid_utf8, "Input is not valid UTF-8");
        }

        auto target = registry ? registry->resolve_tag(languages.target)
                               : normalize_language_tag(languages.target);
        if (!target) {
            return std::move(target).error();
        }

        const bool source_is_auto = is_auto_language(languages.source);
        LanguageTag resolved_source;
        if (source_is_auto) {
            if (!detector) {
                return fail(TranslationErrorCode::unsupported_language,
                            "Language detection is not configured");
            }
            if (text.empty()) {
                return fail(TranslationErrorCode::unsupported_language,
                            "Cannot detect source language for empty input");
            }
            LanguageDetectionOptions det_opts;
            if (registry) {
                for (const auto& reg_pair : registry->pairs()) {
                    if (reg_pair.target == target.value()) {
                        det_opts.allowed_languages.push_back(reg_pair.source);
                    }
                }
                if (std::find(det_opts.allowed_languages.begin(), det_opts.allowed_languages.end(),
                              target.value()) == det_opts.allowed_languages.end()) {
                    det_opts.allowed_languages.push_back(target.value());
                }
            }
            auto detected = detector->detect(text, det_opts);
            if (!detected) {
                return std::move(detected).error();
            }
            if (!detected.value().is_reliable || detected.value().language == "und") {
                return fail(TranslationErrorCode::unsupported_language,
                            "Unable to reliably detect source language");
            }
            auto norm_detected = registry ? registry->resolve_tag(detected.value().language)
                                          : normalize_language_tag(detected.value().language);
            if (!norm_detected) {
                return std::move(norm_detected).error();
            }
            resolved_source = std::move(norm_detected).value();
        } else {
            auto source = registry ? registry->resolve_tag(languages.source)
                                   : normalize_language_tag(languages.source);
            if (!source) {
                return std::move(source).error();
            }
            resolved_source = std::move(source).value();
        }

        LanguagePair pair{std::move(resolved_source), std::move(target).value()};
        if (stop.stop_requested()) {
            return fail(TranslationErrorCode::cancelled, "Translation cancelled");
        }
        if (source_is_auto && pair.source == pair.target) {
            auto pp_valid = validate_placeholder_options(options);
            if (!pp_valid) {
                return std::move(pp_valid).error();
            }
            if (text.size() > config.max_output_bytes) {
                return fail(TranslationErrorCode::translation_failed,
                            "Output exceeds configured byte limit");
            }
            return TranslationResult{std::string(text), std::move(pair), {}, {}, {}, false};
        }

        auto options_valid = validate_translation_options(pair, options, registry);
        if (!options_valid) {
            return std::move(options_valid).error();
        }
        if (pair.source == pair.target || text.empty()) {
            if (text.size() > config.max_output_bytes) {
                return fail(TranslationErrorCode::translation_failed,
                            "Output exceeds configured byte limit");
            }
            return TranslationResult{std::string(text), std::move(pair), {}, {}, {}, false};
        }
        if (registry && !registry->supports_pair(pair)) {
            return fail(TranslationErrorCode::unsupported_language_pair,
                        "Language pair is not registered");
        }
        if (!engine) {
            return fail(TranslationErrorCode::engine_unavailable,
                        "No translation engine configured");
        }
        engine_id = engine->descriptor().engine_id;
        if (engine_id.empty()) {
            return fail(TranslationErrorCode::internal_error, "Engine identity is empty");
        }
        if (!engine->supports(pair)) {
            return fail(TranslationErrorCode::unsupported_language_pair,
                        "Engine does not support pair");
        }
        auto resolved = engine->resolve_model(pair);
        if (!resolved) {
            return with_engine(std::move(resolved).error());
        }
        const auto& model = resolved.value();
        if (model.engine_id != engine_id || model.model_id.empty() || model.version.empty() ||
            model.max_concurrency == 0 || !model.supports(pair)) {
            return fail(TranslationErrorCode::internal_error, "Inconsistent model descriptor");
        }
        if (model.max_input_bytes && text.size() > *model.max_input_bytes) {
            return fail(TranslationErrorCode::input_too_large, "Input exceeds model byte limit");
        }

        std::string prepared_text;
        std::string_view prepared_view = text;
        std::vector<ProtectedSpan> protected_spans;
        std::unordered_map<std::string, std::string> glossary_replacements;
        std::optional<PlaceholderProtector> protector;

        if (options.placeholder_protection) {
            protector.emplace(*options.placeholder_protection);
            std::vector<std::string_view> avoid_substrings;
            if (options.glossary && !options.glossary->empty()) {
                avoid_substrings = options.glossary->target_terms();
            }
            auto protected_res = protector->protect(prepared_view, avoid_substrings);
            if (!protected_res) {
                return std::move(protected_res).error();
            }
            prepared_text = std::move(protected_res.value().text);
            prepared_view = prepared_text;
            protected_spans = std::move(protected_res.value().spans);
        }

        if (options.glossary && !options.glossary->empty()) {
            std::vector<std::string> skip_tokens;
            skip_tokens.reserve(protected_spans.size());
            for (const auto& span : protected_spans) {
                skip_tokens.push_back(span.token);
            }
            auto masked = options.glossary->apply_before_translation(prepared_view, skip_tokens);
            if (!masked) {
                return std::move(masked).error();
            }
            prepared_text = std::move(masked.value().text);
            prepared_view = prepared_text;
            glossary_replacements = std::move(masked.value().replacements);
        }

        if (prepared_view.size() > config.max_input_bytes) {
            return fail(TranslationErrorCode::input_too_large,
                        "Prepared input exceeds configured byte limit");
        }
        if (model.max_input_bytes && prepared_view.size() > *model.max_input_bytes) {
            return fail(TranslationErrorCode::input_too_large,
                        "Prepared input exceeds model byte limit");
        }
        if (stop.stop_requested()) {
            return fail(TranslationErrorCode::cancelled, "Translation cancelled");
        }

        std::string output;
        bool from_cache = false;
        const bool cache_enabled = (cache != nullptr && options.use_cache);
        TranslationCacheKey cache_key;
        if (cache_enabled) {
            cache_key = TranslationCacheKey{
                pair, engine_id, model.model_id, model.version, std::string(prepared_view),
            };
            if (auto cached = cache->get(cache_key)) {
                output = std::move(*cached);
                from_cache = true;
            }
        }

        if (!from_cache) {
            auto translated = [&]() -> Result<EngineTranslationResult> {
                auto lease = provider.acquire(engine, model, stop);
                if (!lease) {
                    return std::move(lease).error();
                }
                if (!lease.value()) {
                    return TranslationError{TranslationErrorCode::internal_error,
                                            "Provider returned an empty lease", engine_id};
                }
                if (stop.stop_requested()) {
                    return TranslationError{TranslationErrorCode::cancelled,
                                            "Translation cancelled", engine_id};
                }
                return lease.value().model().translate({prepared_view, pair}, stop);
            }();

            if (stop.stop_requested()) {
                return fail(TranslationErrorCode::cancelled, "Translation cancelled");
            }
            if (!translated) {
                return with_engine(std::move(translated).error());
            }

            output = std::move(translated.value().text);
            if (!is_valid_utf8(output)) {
                return fail(TranslationErrorCode::translation_failed,
                            "Engine output is not valid UTF-8");
            }
        }

        std::string engine_output_for_cache;
        if (cache_enabled && !from_cache) {
            engine_output_for_cache = output;
        }

        if (!glossary_replacements.empty()) {
            auto restored =
                options.glossary->restore_after_translation(output, glossary_replacements);
            if (!restored) {
                return with_engine(std::move(restored).error());
            }
            output = std::move(restored).value();
        }

        if (!protected_spans.empty()) {
            auto restored = protector->restore(output, protected_spans);
            if (!restored) {
                return with_engine(std::move(restored).error());
            }
            output = std::move(restored).value();
        }

        if (output.size() > config.max_output_bytes) {
            return fail(TranslationErrorCode::translation_failed,
                        "Output exceeds configured byte limit");
        }
        if (!is_valid_utf8(output)) {
            return fail(TranslationErrorCode::translation_failed,
                        "Restored output is not valid UTF-8");
        }
        if (cache_enabled && !from_cache) {
            cache->put(std::move(cache_key), std::move(engine_output_for_cache));
        }
        return TranslationResult{std::move(output), std::move(pair), engine_id,
                                 model.model_id,    model.version,   from_cache};
    } catch (const std::bad_alloc&) {
        return fail(TranslationErrorCode::insufficient_memory, "Translation allocation failed");
    } catch (...) {
        return fail(TranslationErrorCode::internal_error,
                    "Unexpected exception at translation boundary");
    }
}

}  // namespace breezly::detail
