#include "breezly_translate/translator.hpp"

#include <utility>

#include "breezly_translate/core/translation_pipeline.hpp"
#include "breezly_translate/resource/standalone_provider.hpp"

namespace breezly_translate {

Translator::Translator(std::shared_ptr<ITranslationBackend> backend, TranslatorConfig config,
                       std::shared_ptr<IModelProvider> provider,
                       std::shared_ptr<TranslationCache> cache,
                       std::shared_ptr<const LanguageRegistry> registry,
                       std::shared_ptr<const ILanguageDetector> detector)
    : backend_(std::move(backend)),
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
    return detector_->detect(text, options);
}

Result<TranslationResult> Translator::translate(const TranslationRequest& request,
                                                std::stop_token stop) const {
    return detail::run_pipeline(backend_, *provider_, config_, request, stop, cache_.get(),
                                registry_.get(), detector_.get());
}

Result<TranslationSession> Translator::create_session(const LanguagePair& languages,
                                                      TranslationOptions options) const {
    auto normalized = resolve_requested_pair(languages);
    if (!normalized) {
        return std::move(normalized).error();
    }
    auto options_valid = detail::validate_translation_options(normalized.value(), options);
    if (!options_valid) {
        return std::move(options_valid).error();
    }
    return TranslationSession(backend_, provider_, config_, std::move(normalized).value(),
                              std::move(options), cache_, registry_);
}

Result<TranslationStream> Translator::create_stream(const LanguagePair& languages,
                                                    StreamOptions options) const {
    if (options.max_buffer_bytes == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Stream max_buffer_bytes must be greater than zero",
                                {}};
    }
    auto normalized = resolve_requested_pair(languages);
    if (!normalized) {
        return std::move(normalized).error();
    }
    auto options_valid =
        detail::validate_translation_options(normalized.value(), options.translation_options);
    if (!options_valid) {
        return std::move(options_valid).error();
    }
    return TranslationStream(backend_, provider_, config_, std::move(normalized).value(),
                             std::move(options), cache_, registry_);
}

}  // namespace breezly_translate
