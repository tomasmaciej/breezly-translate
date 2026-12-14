#pragma once

#include <memory>
#include <stop_token>
#include <string_view>

#include "breezly/cache/translation_cache.hpp"
#include "breezly/core/translation_session.hpp"
#include "breezly/language/language_detector.hpp"
#include "breezly/language/language_registry.hpp"
#include "breezly/resource/model_provider.hpp"
#include "breezly/streaming/translation_stream.hpp"
#include "breezly/translation_types.hpp"

namespace breezly {

// Immutable configuration. Concurrent translate() calls are supported subject to port contracts.
class Translator {
   public:
    explicit Translator(std::shared_ptr<ITranslationEngine> engine, TranslatorConfig config = {},
                        std::shared_ptr<IModelProvider> provider = {},
                        std::shared_ptr<TranslationCache> cache = {},
                        std::shared_ptr<const LanguageRegistry> registry = {},
                        std::shared_ptr<const ILanguageDetector> detector = {});

    Translator(const Translator&) = default;
    Translator& operator=(const Translator&) = delete;
    Translator(Translator&&) noexcept = default;
    Translator& operator=(Translator&&) = delete;

    [[nodiscard]] const std::shared_ptr<TranslationCache>& cache() const noexcept {
        return cache_;
    }
    [[nodiscard]] const std::shared_ptr<const LanguageRegistry>& registry() const noexcept {
        return registry_;
    }
    [[nodiscard]] const std::shared_ptr<const ILanguageDetector>& detector() const noexcept {
        return detector_;
    }

    [[nodiscard]] Result<LanguageDetectionResult> detect_language(
        std::string_view text, const LanguageDetectionOptions& options = {}) const;

    [[nodiscard]] Result<TranslationResult> translate(const TranslationRequest& request,
                                                      std::stop_token stop = {}) const;

    [[nodiscard]] Result<TranslationSession> create_session(const LanguagePair& languages,
                                                            TranslationOptions options = {}) const;

    [[nodiscard]] Result<TranslationStream> create_stream(const LanguagePair& languages,
                                                          StreamOptions options = {}) const;

   private:
    Result<LanguagePair> resolve_requested_pair(const LanguagePair& languages) const;

    std::shared_ptr<ITranslationEngine> engine_;
    TranslatorConfig config_;
    std::shared_ptr<IModelProvider> provider_;
    std::shared_ptr<TranslationCache> cache_;
    std::shared_ptr<const LanguageRegistry> registry_;
    std::shared_ptr<const ILanguageDetector> detector_;
};

}  // namespace breezly
