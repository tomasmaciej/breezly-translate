#pragma once

#include <variant>

#include "breezly_translate/translator.hpp"

namespace breezly_translate::detail {

[[nodiscard]] Result<std::monostate> validate_translation_options(
    const LanguagePair& normalized_pair, const TranslationOptions& options);

Result<TranslationResult> run_pipeline(const std::shared_ptr<ITranslationBackend>& backend,
                                       IModelProvider& provider, const TranslatorConfig& config,
                                       const TranslationRequest& request, std::stop_token stop);

}  // namespace breezly_translate::detail
