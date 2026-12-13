#pragma once

#include <string>
#include <string_view>

#include "breezly/result.hpp"

namespace breezly {

using LanguageTag = std::string;

struct LanguagePair {
    LanguageTag source;
    LanguageTag target;
    bool operator==(const LanguagePair&) const = default;
};

// MVP: two/three-letter language, optional script, optional region.
// Returns canonical ASCII casing, not a registry-validated BCP 47 tag.
[[nodiscard]] Result<LanguageTag> normalize_language_tag(std::string_view tag);

}  // namespace breezly
