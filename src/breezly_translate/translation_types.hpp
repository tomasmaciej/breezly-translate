#pragma once

#include <cstddef>
#include <string>

#include "breezly_translate/language/language_tag.hpp"

namespace breezly_translate {

struct TranslationRequest {
    std::string text;
    LanguagePair languages;
};

struct TranslationResult {
    std::string text;
    LanguagePair languages;
    std::string backend_id;
    std::string model_id;
    std::string model_version;
};

struct TranslatorConfig {
    std::size_t max_input_bytes = 1024 * 1024;
    std::size_t max_output_bytes = 4 * 1024 * 1024;
};

}  // namespace breezly_translate
