#pragma once

#include <variant>

#include "breezly/cache/translation_cache.hpp"
#include "breezly/language/language_detector.hpp"
#include "breezly/language/language_registry.hpp"
#include "breezly/translator.hpp"

namespace breezly::detail {

[[nodiscard]] Result<std::monostate> validate_translation_options(
    const LanguagePair& normalized_pair, const TranslationOptions& options);

Result<TranslationResult> run_pipeline(const std::shared_ptr<ITranslationEngine>& engine,
                                       IModelProvider& provider, const TranslatorConfig& config,
                                       const TranslationRequest& request, std::stop_token stop,
                                       TranslationCache* cache = nullptr,
                                       const LanguageRegistry* registry = nullptr,
                                       const ILanguageDetector* detector = nullptr);

}  // namespace breezly::detail
