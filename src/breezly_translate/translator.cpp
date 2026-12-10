#include "breezly_translate/translator.hpp"

#include <utility>

#include "breezly_translate/core/translation_pipeline.hpp"
#include "breezly_translate/resource/standalone_provider.hpp"

namespace breezly_translate {

Translator::Translator(std::shared_ptr<ITranslationBackend> backend, TranslatorConfig config,
                       std::shared_ptr<IModelProvider> provider)
    : backend_(std::move(backend)),
      config_(config),
      provider_(provider ? std::move(provider) : std::make_shared<StandaloneModelProvider>()) {}

Result<TranslationResult> Translator::translate(const TranslationRequest& request,
                                                std::stop_token stop) const {
    return detail::run_pipeline(backend_, *provider_, config_, request, stop);
}

Result<TranslationStream> Translator::create_stream(const LanguagePair& languages,
                                                    StreamOptions options) const {
    if (options.max_buffer_bytes == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Stream max_buffer_bytes must be greater than zero",
                                {}};
    }
    auto source = normalize_language_tag(languages.source);
    if (!source) {
        return std::move(source).error();
    }
    auto target = normalize_language_tag(languages.target);
    if (!target) {
        return std::move(target).error();
    }
    LanguagePair normalized{std::move(source).value(), std::move(target).value()};
    return TranslationStream(backend_, provider_, config_, std::move(normalized),
                             std::move(options));
}

}  // namespace breezly_translate
