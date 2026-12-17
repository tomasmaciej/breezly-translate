#include "breezly/core/translation_session.hpp"

#include <new>
#include <utility>

#include "breezly/core/translation_pipeline.hpp"

namespace breezly {

TranslationSession::TranslationSession(std::shared_ptr<ITranslationEngine> engine,
                                       std::shared_ptr<IModelProvider> provider,
                                       TranslatorConfig config, LanguagePair languages,
                                       TranslationOptions options,
                                       std::shared_ptr<TranslationCache> cache,
                                       std::shared_ptr<const LanguageRegistry> registry)
    : engine_(std::move(engine)),
      provider_(std::move(provider)),
      config_(config),
      languages_(std::move(languages)),
      options_(std::move(options)),
      cache_(std::move(cache)),
      registry_(std::move(registry)) {}

Result<TranslationResult> TranslationSession::translate(std::string_view text,
                                                        std::stop_token stop) const {
    if (!provider_) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "TranslationSession is in a moved-from state",
                                {}};
    }
    try {
        return detail::run_pipeline(engine_, *provider_, config_, text, languages_, options_, stop,
                                    cache_.get(), registry_.get());
    } catch (const std::bad_alloc&) {
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Session translation allocation failed", {}};
    } catch (...) {
        return TranslationError{TranslationErrorCode::internal_error,
                                "Unexpected exception during session translation",
                                {}};
    }
}

Result<TranslationStream> TranslationSession::create_stream(StreamOptions options) const {
    if (!provider_) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "TranslationSession is in a moved-from state",
                                {}};
    }
    if (options.max_buffer_bytes == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Stream max_buffer_bytes must be greater than zero",
                                {}};
    }
    if (!options.translation_options.glossary) {
        options.translation_options.glossary = options_.glossary;
    }
    if (!options.translation_options.placeholder_protection) {
        options.translation_options.placeholder_protection = options_.placeholder_protection;
    }
    if (!options.use_cache_override) {
        options.translation_options.use_cache = options_.use_cache;
    }
    auto options_valid = detail::validate_translation_options(
        languages_, options.translation_options, registry_.get());
    if (!options_valid) {
        return std::move(options_valid).error();
    }
    return TranslationStream(engine_, provider_, config_, languages_, std::move(options), cache_,
                             registry_);
}

}  // namespace breezly
