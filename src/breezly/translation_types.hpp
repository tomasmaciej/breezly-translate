#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

#include "breezly/language/language_tag.hpp"
#include "breezly/text/glossary.hpp"
#include "breezly/text/placeholder_protection.hpp"

namespace breezly {

struct TranslationOptions {
    std::shared_ptr<const Glossary> glossary = {};
    std::optional<PlaceholderProtectionOptions> placeholder_protection = {};
    bool use_cache = true;
};

struct TranslationRequest {
    std::string text;
    LanguagePair languages;
    TranslationOptions options = {};
};

struct TranslationResult {
    std::string text;
    LanguagePair languages;
    std::string engine_id;
    std::string model_id;
    std::string model_version;
    bool from_cache = false;
};

struct TranslatorConfig {
    std::size_t max_input_bytes = 1024 * 1024;
    std::size_t max_output_bytes = 4 * 1024 * 1024;
};

}  // namespace breezly
