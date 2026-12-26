#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "breezly/text/placeholder_protection.hpp"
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

    const std::uint8_t flags = data[0];
    breezly::PlaceholderProtectionOptions opts;
    opts.protect_braced_variables = (flags & 0x01U) != 0;
    opts.protect_identifiers = (flags & 0x02U) != 0;
    opts.protect_urls = (flags & 0x04U) != 0;
    opts.protect_html_tags = (flags & 0x08U) != 0;
    opts.protect_inline_code = (flags & 0x10U) != 0;
    opts.protect_printf_tokens = (flags & 0x20U) != 0;

    std::string_view remaining(reinterpret_cast<const char*>(data + 1), size - 1);

    if ((flags & 0x40U) != 0 && !remaining.empty()) {
        const std::size_t literal_count = static_cast<unsigned char>(remaining[0]) % 4U;
        remaining.remove_prefix(1);
        for (std::size_t i = 0; i < literal_count && !remaining.empty(); ++i) {
            opts.custom_literals.emplace_back(consume_nul_field(remaining));
        }
    }

    std::vector<std::string_view> avoid;
    if ((flags & 0x80U) != 0 && !remaining.empty()) {
        const std::size_t avoid_count = static_cast<unsigned char>(remaining[0]) % 3U;
        remaining.remove_prefix(1);
        for (std::size_t i = 0; i < avoid_count && !remaining.empty(); ++i) {
            avoid.push_back(consume_nul_field(remaining));
        }
    }

    const std::string_view text = remaining;
    breezly::PlaceholderProtector protector(std::move(opts));
    auto protected_res = protector.protect(text, avoid);
    if (!protected_res) {
        return 0;
    }

    const auto& prot = protected_res.value();
    check(breezly::is_valid_utf8(prot.text));

    for (const auto& span : prot.spans) {
        for (std::string_view a : avoid) {
            check(a.find(span.token) == std::string_view::npos);
        }
    }

    // Exact 1:1 round-trip invariant on unmodified protected text.
    auto restored = protector.restore(prot.text, prot.spans);
    check(restored.has_value());
    check(restored.value() == text);

    // Exercise restore() corruption paths with untrusted translated output.
    (void)protector.restore(text, prot.spans);

    return 0;
}
