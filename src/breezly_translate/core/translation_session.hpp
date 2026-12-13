#pragma once

#include <memory>
#include <stop_token>
#include <string_view>

#include "breezly_translate/cache/translation_cache.hpp"
#include "breezly_translate/language/language_registry.hpp"
#include "breezly_translate/resource/model_provider.hpp"
#include "breezly_translate/result.hpp"
#include "breezly_translate/streaming/translation_stream.hpp"
#include "breezly_translate/translation_types.hpp"

namespace breezly_translate {

// Logical translation context (normalized language pair, glossary, placeholder options).
// Does not pin or own a loaded model: models may be unloaded and reloaded across calls.
// Immutable configuration; concurrent translate() calls are supported subject to port contracts.
class TranslationSession {
   public:
    TranslationSession(const TranslationSession&) = default;
    TranslationSession& operator=(const TranslationSession&) = delete;
    TranslationSession(TranslationSession&&) noexcept = default;
    TranslationSession& operator=(TranslationSession&&) = delete;
    ~TranslationSession() = default;

    [[nodiscard]] const LanguagePair& languages() const noexcept {
        return languages_;
    }
    [[nodiscard]] const TranslationOptions& options() const noexcept {
        return options_;
    }

    [[nodiscard]] Result<TranslationResult> translate(std::string_view text,
                                                      std::stop_token stop = {}) const;

    // Creates a stream bound to this session's language pair.
    // Inherits session glossary/placeholder options unless overridden in StreamOptions.
    [[nodiscard]] Result<TranslationStream> create_stream(StreamOptions options = {}) const;

   private:
    friend class Translator;

    TranslationSession(std::shared_ptr<ITranslationBackend> backend,
                       std::shared_ptr<IModelProvider> provider, TranslatorConfig config,
                       LanguagePair languages, TranslationOptions options,
                       std::shared_ptr<TranslationCache> cache,
                       std::shared_ptr<const LanguageRegistry> registry);

    std::shared_ptr<ITranslationBackend> backend_;
    std::shared_ptr<IModelProvider> provider_;
    TranslatorConfig config_;
    LanguagePair languages_;
    TranslationOptions options_;
    std::shared_ptr<TranslationCache> cache_;
    std::shared_ptr<const LanguageRegistry> registry_;
};

}  // namespace breezly_translate
