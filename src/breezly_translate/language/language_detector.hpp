#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include "breezly_translate/language/language_tag.hpp"
#include "breezly_translate/result.hpp"

namespace breezly_translate {

struct LanguageDetectionCandidate {
    LanguageTag language;
    float confidence = 0.0f;
};

struct LanguageDetectionResult {
    // Canonical BCP 47 tag, or "und" when language cannot be determined.
    LanguageTag language;
    float confidence = 0.0f;
    bool is_reliable = false;
    std::vector<LanguageDetectionCandidate> candidates;
};

struct LanguageDetectionOptions {
    std::size_t max_candidates = 3;
    float min_confidence = 0.5f;
    // Optional whitelist of allowed BCP 47 tags (empty = unrestricted).
    std::vector<LanguageTag> allowed_languages = {};
};

// Port interface for language detection (pluggable: heuristic, CLD3, FastText, ML Kit, etc.).
// Implementations must be thread-safe for concurrent detect() calls.
class ILanguageDetector {
   public:
    virtual ~ILanguageDetector() = default;

    [[nodiscard]] virtual Result<LanguageDetectionResult> detect(
        std::string_view text, const LanguageDetectionOptions& options = {}) const = 0;
};

// Zero-dependency UTF-8 script + diacritic + stopword heuristic detector.
// Supports major non-Latin scripts (zh, ja, ko, ru, uk, el, ar, he, hi, th) and
// common Latin-script languages (en, pl, de, fr, es, it, pt).
class HeuristicLanguageDetector final : public ILanguageDetector {
   public:
    [[nodiscard]] Result<LanguageDetectionResult> detect(
        std::string_view text, const LanguageDetectionOptions& options = {}) const override;
};

}  // namespace breezly_translate
