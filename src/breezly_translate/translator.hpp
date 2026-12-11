#pragma once

#include <memory>
#include <stop_token>

#include "breezly_translate/core/translation_session.hpp"
#include "breezly_translate/resource/model_provider.hpp"
#include "breezly_translate/streaming/translation_stream.hpp"
#include "breezly_translate/translation_types.hpp"

namespace breezly_translate {

// Immutable configuration. Concurrent translate() calls are supported subject to port contracts.
class Translator {
   public:
    explicit Translator(std::shared_ptr<ITranslationBackend> backend, TranslatorConfig config = {},
                        std::shared_ptr<IModelProvider> provider = {});

    Translator(const Translator&) = default;
    Translator& operator=(const Translator&) = delete;

    [[nodiscard]] Result<TranslationResult> translate(const TranslationRequest& request,
                                                      std::stop_token stop = {}) const;

    [[nodiscard]] Result<TranslationSession> create_session(const LanguagePair& languages,
                                                            TranslationOptions options = {}) const;

    [[nodiscard]] Result<TranslationStream> create_stream(const LanguagePair& languages,
                                                          StreamOptions options = {}) const;

   private:
    std::shared_ptr<ITranslationBackend> backend_;
    TranslatorConfig config_;
    std::shared_ptr<IModelProvider> provider_;
};

}  // namespace breezly_translate
