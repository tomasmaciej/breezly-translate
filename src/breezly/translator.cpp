#include "breezly/translator.hpp"

#include <new>
#include <utility>

#include "breezly/core/translation_pipeline.hpp"
#include "breezly/resource/standalone_provider.hpp"

namespace breezly {

Translator::Translator(std::shared_ptr<ITranslationEngine> engine, TranslatorConfig config,
                       std::shared_ptr<IModelProvider> provider,
                       std::shared_ptr<TranslationCache> cache,
                       std::shared_ptr<const LanguageRegistry> registry,
                       std::shared_ptr<const ILanguageDetector> detector)
    : engine_(std::move(engine)),
      config_(config),
      provider_(provider ? std::move(provider) : std::make_shared<StandaloneModelProvider>()),
      cache_(std::move(cache)),
      registry_(std::move(registry)),
      detector_(detector ? std::move(detector) : std::make_shared<HeuristicLanguageDetector>()) {}

Result<LanguagePair> Translator::resolve_requested_pair(const LanguagePair& languages) const {
    auto source = registry_ ? registry_->resolve_tag(languages.source)
                            : normalize_language_tag(languages.source);
    if (!source) {
        return std::move(source).error();
    }
    auto target = registry_ ? registry_->resolve_tag(languages.target)
                            : normalize_language_tag(languages.target);
    if (!target) {
        return std::move(target).error();
    }
    LanguagePair normalized{std::move(source).value(), std::move(target).value()};
    if (registry_ && normalized.source != normalized.target &&
        !registry_->supports_pair(normalized)) {
        return TranslationError{
            TranslationErrorCode::unsupported_language_pair, "Language pair is not registered", {}};
    }
    return normalized;
}

Result<LanguageDetectionResult> Translator::detect_language(
    std::string_view text, const LanguageDetectionOptions& options) const {
    if (!detector_) {
        return TranslationError{
            TranslationErrorCode::unsupported_language, "Language detection is not configured", {}};
    }
    if (text.size() > config_.max_input_bytes) {
        return TranslationError{
            TranslationErrorCode::input_too_large, "Input exceeds configured byte limit", {}};
    }
    try {
        return detector_->detect(text, options);
    } catch (const std::bad_alloc&) {
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Language detection allocation failed", {}};
    } catch (...) {
        return TranslationError{TranslationErrorCode::internal_error,
                                "Unexpected exception during language detection",
                                {}};
    }
}

Result<TranslationResult> Translator::translate(const TranslationRequest& request,
                                                std::stop_token stop) const {
    if (!provider_) {
        return TranslationError{
            TranslationErrorCode::invalid_argument, "Translator is in a moved-from state", {}};
    }
    return detail::run_pipeline(engine_, *provider_, config_, request.text, request.languages,
                                request.options, stop, cache_.get(), registry_.get(),
                                detector_.get());
}

Result<TranslationSession> Translator::create_session(const LanguagePair& languages,
                                                      TranslationOptions options) const {
    if (!provider_) {
        return TranslationError{
            TranslationErrorCode::invalid_argument, "Translator is in a moved-from state", {}};
    }
    auto normalized = resolve_requested_pair(languages);
    if (!normalized) {
        return std::move(normalized).error();
    }
    auto options_valid =
        detail::validate_translation_options(normalized.value(), options, registry_.get());
    if (!options_valid) {
        return std::move(options_valid).error();
    }
    return TranslationSession(engine_, provider_, config_, std::move(normalized).value(),
                              std::move(options), cache_, registry_);
}

Result<TranslationStream> Translator::create_stream(const LanguagePair& languages,
                                                    StreamOptions options) const {
    if (!provider_) {
        return TranslationError{
            TranslationErrorCode::invalid_argument, "Translator is in a moved-from state", {}};
    }
    if (options.max_buffer_bytes == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Stream max_buffer_bytes must be greater than zero",
                                {}};
    }
    auto normalized = resolve_requested_pair(languages);
    if (!normalized) {
        return std::move(normalized).error();
    }
    auto options_valid = detail::validate_translation_options(
        normalized.value(), options.translation_options, registry_.get());
    if (!options_valid) {
        return std::move(options_valid).error();
    }
    return TranslationStream(engine_, provider_, config_, std::move(normalized).value(),
                             std::move(options), cache_, registry_);
}

}  // namespace breezly
