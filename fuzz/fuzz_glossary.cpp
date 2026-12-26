#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "breezly/text/glossary.hpp"
#include "breezly/text/utf8.hpp"

namespace {

void check(bool condition) {
    if (!condition) {
        std::abort();
    }
}

std::string_view consume_nul_field(std::string_view& remaining) {
    const std::size_t nul = remaining.find('\0');
    if (nul == std::string_view::npos) {
        std::string_view field = remaining;
        remaining = {};
        return field;
    }
    std::string_view field = remaining.substr(0, nul);
    remaining.remove_prefix(nul + 1);
    return field;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) {
        return 0;
    }

    const std::uint8_t header = data[0];
    const std::size_t rule_count = header & 0x07U;
    const std::size_t skip_count = (header >> 3) & 0x03U;

    std::string_view remaining(reinterpret_cast<const char*>(data + 1), size - 1);

    breezly::Glossary glossary({"en", "pl"});
    for (std::size_t i = 0; i < rule_count && !remaining.empty(); ++i) {
        const auto rule_flags = static_cast<unsigned char>(remaining[0]);
        remaining.remove_prefix(1);
        const std::string_view src = consume_nul_field(remaining);
        const std::string_view dst = consume_nul_field(remaining);
        const bool case_sensitive = (rule_flags & 0x01U) != 0;
        const bool whole_word = (rule_flags & 0x02U) != 0;
        (void)glossary.add_rule(src, dst, case_sensitive, whole_word);
    }

    std::vector<std::string> skip_tokens;
    skip_tokens.reserve(skip_count);
    for (std::size_t i = 0; i < skip_count && !remaining.empty(); ++i) {
        skip_tokens.emplace_back(consume_nul_field(remaining));
    }

    const std::string_view text = remaining;
    auto masked = glossary.apply_before_translation(text, skip_tokens);
    if (!masked) {
        return 0;
    }

    check(breezly::is_valid_utf8(masked.value().text));
    if (glossary.empty()) {
        check(masked.value().text == text);
        check(masked.value().replacements.empty());
    }

    // Restoring the exact masked output must always succeed and produce valid UTF-8.
    auto restored =
        glossary.restore_after_translation(masked.value().text, masked.value().replacements);
    check(restored.has_value());
    check(breezly::is_valid_utf8(restored.value()));

    // Also fuzz restore_after_translation on untrusted input where tokens may be missing/corrupted.
    (void)glossary.restore_after_translation(text, masked.value().replacements);

    return 0;
}
