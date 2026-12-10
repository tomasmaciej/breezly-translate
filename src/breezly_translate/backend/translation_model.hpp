#pragma once

#include <stop_token>
#include <string>
#include <string_view>

#include "breezly_translate/language/language_tag.hpp"
#include "breezly_translate/result.hpp"

namespace breezly_translate {

struct BackendTranslationRequest {
    std::string_view text;
    const LanguagePair& languages;
};

struct BackendTranslationResult {
    std::string text;
};

class ITranslationModel {
   public:
    virtual ~ITranslationModel() = default;
    // Synchronous; request references must not escape this call. Cancellation is cooperative.
    virtual Result<BackendTranslationResult> translate(const BackendTranslationRequest& request,
                                                       std::stop_token stop = {}) = 0;
};

}  // namespace breezly_translate
