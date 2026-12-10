#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

namespace breezly_translate {

class ISentenceSegmenter {
   public:
    virtual ~ISentenceSegmenter() = default;
    // Returns strictly increasing byte offsets in (0, text.size()] marking confirmed
    // sentence boundaries in valid UTF-8 text. Trailing incomplete sentences are not included.
    [[nodiscard]] virtual std::vector<std::size_t> find_boundaries(std::string_view text) const = 0;
};

// Rule-based segmenter for streaming text.
// Detects boundaries after '.', '!', '?' (followed by whitespace), CJK terminators,
// and paragraph breaks ("\n\n"), with basic protection for decimals and common abbreviations.
class DefaultSentenceSegmenter final : public ISentenceSegmenter {
   public:
    [[nodiscard]] std::vector<std::size_t> find_boundaries(std::string_view text) const override;
};

}  // namespace breezly_translate
