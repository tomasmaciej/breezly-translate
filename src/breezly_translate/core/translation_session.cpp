#include "breezly_translate/core/translation_session.hpp"

#include <string>
#include <utility>

#include "breezly_translate/core/translation_pipeline.hpp"

namespace breezly_translate {

TranslationSession::TranslationSession(std::shared_ptr<ITranslationBackend> backend,
                                       std::shared_ptr<IModelProvider> provider,
                                       TranslatorConfig config, LanguagePair languages,
                                       TranslationOptions options)
    : backend_(std::move(backend)),
      provider_(std::move(provider)),
      config_(config),
      languages_(std::move(languages)),
      options_(std::move(options)) {}

Result<TranslationResult> TranslationSession::translate(std::string_view text,
                                                        std::stop_token stop) const {
    return detail::run_pipeline(backend_, *provider_, config_,
                                TranslationRequest{std::string(text), languages_, options_}, stop);
}

Result<TranslationStream> TranslationSession::create_stream(StreamOptions options) const {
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
    auto options_valid =
        detail::validate_translation_options(languages_, options.translation_options);
    if (!options_valid) {
        return std::move(options_valid).error();
    }
    return TranslationStream(backend_, provider_, config_, languages_, std::move(options));
}

}  // namespace breezly_translate
