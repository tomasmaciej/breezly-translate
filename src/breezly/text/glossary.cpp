#include "breezly/text/glossary.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

#include "breezly/text/utf8.hpp"

namespace breezly {
namespace {

constexpr std::string_view kGlossaryTokenPrefix = "__BREEZLY_GLOSSARY_";
constexpr std::string_view kGlossaryTokenSuffix = "__";

// Single-arena left-child / right-sibling byte Trie for O(token_len) skip-token matching.
// Eliminates O(P^2) linear scans when thousands of placeholders share a common prefix.
class SkipTokenTrie {
   public:
    void build(const std::vector<std::string>& tokens) {
        std::size_t total_bytes = 0;
        for (const auto& tok : tokens) {
            total_bytes += tok.size();
        }
        if (total_bytes == 0) {
            return;
        }
        nodes_.reserve(std::min<std::size_t>(total_bytes + 1, 65536));
        nodes_.emplace_back();  // Index 0 = dummy root sentinel.
        for (const auto& tok : tokens) {
            if (tok.empty()) {
                continue;
            }
            has_any_ = true;
            const auto first_b = static_cast<unsigned char>(tok[0]);
            std::size_t curr = root_child_[first_b];
            if (curr == 0) {
                curr = nodes_.size();
                nodes_.push_back(Node{0, 0, first_b, false});
                root_child_[first_b] = curr;
            }
            for (std::size_t k = 1; k < tok.size(); ++k) {
                const auto b = static_cast<unsigned char>(tok[k]);
                std::size_t child = nodes_[curr].first_child;
                while (child != 0 && nodes_[child].byte != b) {
                    child = nodes_[child].next_sibling;
                }
                if (child == 0) {
                    child = nodes_.size();
                    const std::size_t prev_first = nodes_[curr].first_child;
                    nodes_.push_back(Node{0, prev_first, b, false});
                    nodes_[curr].first_child = child;
                }
                curr = child;
            }
            nodes_[curr].is_terminal = true;
        }
    }

    [[nodiscard]] bool empty() const noexcept {
        return !has_any_;
    }

    [[nodiscard]] std::size_t longest_match(std::string_view text, std::size_t pos) const noexcept {
        if (!has_any_ || pos >= text.size()) {
            return 0;
        }
        std::size_t curr = root_child_[static_cast<unsigned char>(text[pos])];
        if (curr == 0) {
            return 0;
        }
        std::size_t best_len = nodes_[curr].is_terminal ? 1 : 0;
        std::size_t scan = pos + 1;
        while (scan < text.size()) {
            const auto b = static_cast<unsigned char>(text[scan]);
            std::size_t child = nodes_[curr].first_child;
            while (child != 0 && nodes_[child].byte != b) {
                child = nodes_[child].next_sibling;
            }
            if (child == 0) {
                break;
            }
            curr = child;
            ++scan;
            if (nodes_[curr].is_terminal) {
                best_len = scan - pos;
            }
        }
        return best_len;
    }

    [[nodiscard]] bool starts_at(std::string_view text, std::size_t pos) const noexcept {
        if (!has_any_ || pos >= text.size()) {
            return false;
        }
        std::size_t curr = root_child_[static_cast<unsigned char>(text[pos])];
        if (curr == 0) {
            return false;
        }
        if (nodes_[curr].is_terminal) {
            return true;
        }
        std::size_t scan = pos + 1;
        while (scan < text.size()) {
            const auto b = static_cast<unsigned char>(text[scan]);
            std::size_t child = nodes_[curr].first_child;
            while (child != 0 && nodes_[child].byte != b) {
                child = nodes_[child].next_sibling;
            }
            if (child == 0) {
                return false;
            }
            curr = child;
            if (nodes_[curr].is_terminal) {
                return true;
            }
            ++scan;
        }
        return false;
    }

   private:
    struct Node {
        std::size_t first_child = 0;
        std::size_t next_sibling = 0;
        unsigned char byte = 0;
        bool is_terminal = false;
    };

    std::array<std::size_t, 256> root_child_{};
    std::vector<Node> nodes_;
    bool has_any_ = false;
};

std::uint32_t decode_utf8(std::string_view text, std::size_t& idx) noexcept {
    if (idx >= text.size()) {
        return 0;
    }
    const auto b0 = static_cast<unsigned char>(text[idx]);
    if (b0 < 0x80) {
        ++idx;
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0 && idx + 2 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[idx + 1]);
        idx += 2;
        return ((b0 & 0x1FU) << 6) | (b1 & 0x3FU);
    }
    if ((b0 & 0xF0) == 0xE0 && idx + 3 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[idx + 1]);
        const auto b2 = static_cast<unsigned char>(text[idx + 2]);
        idx += 3;
        return ((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU);
    }
    if ((b0 & 0xF8) == 0xF0 && idx + 4 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[idx + 1]);
        const auto b2 = static_cast<unsigned char>(text[idx + 2]);
        const auto b3 = static_cast<unsigned char>(text[idx + 3]);
        idx += 4;
        return ((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) | ((b2 & 0x3FU) << 6) | (b3 & 0x3FU);
    }
    ++idx;
    return 0xFFFD;
}

std::uint32_t decode_utf8_prev(std::string_view text, std::size_t end) noexcept {
    if (end == 0 || end > text.size()) {
        return 0;
    }
    std::size_t pos = end - 1;
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    return decode_utf8(text, pos);
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

inline std::uint32_t fold_ascii(unsigned char b) noexcept {
    return (b >= 'A' && b <= 'Z') ? static_cast<std::uint32_t>(b + ('a' - 'A'))
                                  : static_cast<std::uint32_t>(b);
}

std::uint32_t fold_codepoint(std::uint32_t cp) noexcept {
    if (cp < 0x80) {
        return fold_ascii(static_cast<unsigned char>(cp));
    }
    if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00DE)) {
        return cp + 0x20;
    }
    if (cp == 0x0130) {
        return 'i';  // Turkish dotted İ -> i
    }
    if (cp == 0x0178) {
        return 0x00FF;  // Ÿ -> ÿ
    }
    if (cp >= 0x0100 && cp <= 0x017E) {
        if ((cp <= 0x0136 && (cp % 2 == 0)) || (cp >= 0x0139 && cp <= 0x0147 && (cp % 2 == 1)) ||
            (cp >= 0x014A && cp <= 0x0176 && (cp % 2 == 0)) ||
            (cp >= 0x0179 && cp <= 0x017D && (cp % 2 == 1))) {
            return cp + 1;
        }
    }
    if (cp == 0x01A0 || cp == 0x01AF || cp == 0x0218 || cp == 0x021A) {
        return cp + 1;  // Vietnamese Ơ/Ư, Romanian Ș/Ț
    }
    if (cp == 0x03C2) {
        return 0x03C3;  // Greek final sigma ς -> σ
    }
    if (cp >= 0x0391 && cp <= 0x03AB && cp != 0x03A2) {
        return cp + 0x20;  // Greek Α-Ϋ -> α-ϋ
    }
    switch (cp) {
        case 0x0386:
            return 0x03AC;  // Ά -> ά
        case 0x0388:
            return 0x03AD;  // Έ -> έ
        case 0x0389:
            return 0x03AE;  // Ή -> ή
        case 0x038A:
            return 0x03AF;  // Ί -> ί
        case 0x038C:
            return 0x03CC;  // Ό -> ό
        case 0x038E:
            return 0x03CD;  // Ύ -> ύ
        case 0x038F:
            return 0x03CE;  // Ώ -> ώ
        default:
            break;
    }
    if (cp == 0x1E9E) {
        return 0x00DF;  // ẞ -> ß
    }
    if (cp >= 0x1EA0 && cp <= 0x1EF8 && (cp % 2 == 0)) {
        return cp + 1;  // Vietnamese Latin Extended Additional Ạ-Ỹ -> ạ-ỹ
    }
    if (cp >= 0x0400 && cp <= 0x040F) {
        return cp + 0x50;  // Cyrillic Ѐ-Џ including Ё, Є, І, Ї -> ѐ-џ
    }
    if (cp >= 0x0410 && cp <= 0x042F) {
        return cp + 0x20;  // Cyrillic А-Я -> а-я
    }
    if (cp == 0x0490) {
        return 0x0491;  // Ukrainian Ґ -> ґ
    }
    return cp;
}

std::string normalize_case_utf8(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t idx = 0;
    while (idx < text.size()) {
        append_utf8(out, fold_codepoint(decode_utf8(text, idx)));
    }
    return out;
}

bool is_word_codepoint(std::uint32_t cp) noexcept {
    if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9') ||
        cp == '_') {
        return true;
    }
    if (cp >= 0x00C0 && cp <= 0x024F && cp != 0x00D7 && cp != 0x00F7) {
        return true;
    }
    // Combining diacritical marks (preserves NFD word boundaries, e.g. "cafe\u0301").
    if ((cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
        (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
        (cp >= 0xFE20 && cp <= 0xFE2F)) {
        return true;
    }
    // Greek (excluding punctuation/symbols such as ; U+037E, · U+0387, ʹ/͵/΄/΅/϶).
    if (cp >= 0x0370 && cp <= 0x03FF) {
        return cp != 0x0374 && cp != 0x0375 && cp != 0x037E && cp != 0x0384 && cp != 0x0385 &&
               cp != 0x0387 && cp != 0x03F6;
    }
    // Cyrillic (excluding thousands sign U+0482 and enclosing marks U+0488..U+0489).
    if (cp >= 0x0400 && cp <= 0x04FF) {
        return cp != 0x0482 && cp != 0x0488 && cp != 0x0489;
    }
    // Hebrew letters and vowel/cantillation marks (excluding maqaf ־, paseq ׀, sof pasuq ׃,
    // nun hafukha, geresh ׳, gershayim ״).
    if (cp >= 0x0591 && cp <= 0x05F2) {
        return cp != 0x05BE && cp != 0x05C0 && cp != 0x05C3 && cp != 0x05C6;
    }
    // Arabic letters, diacritics, and digits (excluding Arabic punctuation ، ؛ ؟ ٪..٭ ۔).
    if ((cp >= 0x0620 && cp <= 0x0669) || (cp >= 0x066E && cp <= 0x06D3) || cp == 0x06D5 ||
        (cp >= 0x06D6 && cp <= 0x06DC) || (cp >= 0x06DF && cp <= 0x06E8) ||
        (cp >= 0x06EA && cp <= 0x06FC) || cp == 0x06FF || (cp >= 0x0750 && cp <= 0x077F)) {
        return true;
    }
    // Devanagari letters, combining marks, and digits (excluding danda U+0964, double danda
    // U+0965, and abbreviation sign U+0970).
    if (cp >= 0x0900 && cp <= 0x097F && cp != 0x0964 && cp != 0x0965 && cp != 0x0970) {
        return true;
    }
    if (cp >= 0x1E00 && cp <= 0x1EFF) {
        return true;
    }
    if ((cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x3130 && cp <= 0x318F) ||
        (cp >= 0xAC00 && cp <= 0xD7AF)) {
        return true;
    }
    return false;
}

std::size_t find_child(const std::vector<std::pair<std::uint32_t, std::size_t>>& children,
                       std::uint32_t folded_cp) noexcept {
    if (children.size() <= 8) {
        for (const auto& [edge_cp, child_idx] : children) {
            if (edge_cp == folded_cp) {
                return child_idx;
            }
            if (edge_cp > folded_cp) {
                return 0;
            }
        }
        return 0;
    }
    const auto it = std::lower_bound(
        children.begin(), children.end(), folded_cp,
        [](const auto& entry, std::uint32_t target) noexcept { return entry.first < target; });
    if (it != children.end() && it->first == folded_cp) {
        return it->second;
    }
    return 0;
}

std::string make_glossary_token(std::size_t index) {
    return std::string(kGlossaryTokenPrefix) + std::to_string(index) +
           std::string(kGlossaryTokenSuffix);
}

bool contains_token_prefix(std::string_view sv) noexcept {
    return sv.find(kGlossaryTokenPrefix) != std::string_view::npos;
}

void collect_existing_glossary_ids(std::string_view sv, std::unordered_set<std::size_t>& used_ids) {
    std::size_t p = 0;
    while ((p = sv.find(kGlossaryTokenPrefix, p)) != std::string_view::npos) {
        const std::size_t num_start = p + kGlossaryTokenPrefix.size();
        std::size_t num_end = num_start;
        while (num_end < sv.size() && sv[num_end] >= '0' && sv[num_end] <= '9') {
            ++num_end;
        }
        if (num_end > num_start) {
            // Reserve every "<prefix><digits>" regardless of whether "__" follows, so an emitted
            // glossary token right after "__BREEZLY_GLOSSARY_0" or "__BREEZLY_GLOSSARY_0_" cannot
            // complete a colliding token prefix and corrupt restoration.
            std::size_t id = 0;
            const auto [ptr, ec] = std::from_chars(sv.data() + num_start, sv.data() + num_end, id);
            if (ec == std::errc{} && ptr == sv.data() + num_end) {
                used_ids.insert(id);
            }
            p = num_end;
        } else {
            p = p + 1;
        }
    }
}

}  // namespace

Glossary::Glossary(LanguagePair languages) : languages_(std::move(languages)) {}

std::vector<std::string_view> Glossary::target_terms() const {
    std::vector<std::string_view> terms;
    terms.reserve(rules_.size());
    for (const auto& compiled : rules_) {
        terms.push_back(compiled.rule.target_term);
    }
    return terms;
}

bool Glossary::rule_has_higher_priority(const CompiledRule& a, const CompiledRule& b) noexcept {
    // Among rules terminating at the same folded trie node (matching the exact same input slice),
    // exact case-sensitive rules must always take precedence over case-insensitive rules regardless
    // of multi-byte case-folding byte-length differences (e.g. "straße" CS vs "STRAẞE" CI).
    if (a.rule.case_sensitive != b.rule.case_sensitive) {
        return a.rule.case_sensitive;
    }
    if (a.normalized_source.size() != b.normalized_source.size()) {
        return a.normalized_source.size() > b.normalized_source.size();
    }
    if (a.rule.source_term.size() != b.rule.source_term.size()) {
        return a.rule.source_term.size() > b.rule.source_term.size();
    }
    return a.rule.source_term < b.rule.source_term;
}

std::size_t Glossary::get_or_create_child(std::size_t node_idx, std::uint32_t folded_cp) {
    if (node_idx == 0 && folded_cp < root_ascii_.size()) {
        if (root_ascii_[folded_cp] != 0) {
            return root_ascii_[folded_cp];
        }
        const std::size_t child_idx = trie_.size();
        trie_.emplace_back();
        root_ascii_[folded_cp] = child_idx;
        return child_idx;
    }
    auto& children = trie_[node_idx].children;
    const auto it = std::lower_bound(
        children.begin(), children.end(), folded_cp,
        [](const auto& entry, std::uint32_t target) noexcept { return entry.first < target; });
    if (it != children.end() && it->first == folded_cp) {
        return it->second;
    }
    const std::size_t insert_pos = static_cast<std::size_t>(it - children.begin());
    const std::size_t child_idx = trie_.size();
    trie_.emplace_back();
    // Re-acquire reference after potential vector reallocation of trie_.
    auto& refreshed_children = trie_[node_idx].children;
    refreshed_children.insert(refreshed_children.begin() + static_cast<std::ptrdiff_t>(insert_pos),
                              {folded_cp, child_idx});
    return child_idx;
}

void Glossary::sort_terminal_rules(std::size_t node_idx) {
    auto& terminals = trie_[node_idx].terminal_rules;
    std::sort(terminals.begin(), terminals.end(), [&](std::size_t lhs, std::size_t rhs) noexcept {
        return rule_has_higher_priority(rules_[lhs], rules_[rhs]);
    });
}

Result<std::monostate> Glossary::add_rule(std::string_view source_term,
                                          std::string_view target_term, bool case_sensitive,
                                          bool match_whole_word) {
    if (source_term.empty() || target_term.empty()) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Glossary source and target terms must not be empty",
                                {}};
    }
    if (!is_valid_utf8(source_term) || !is_valid_utf8(target_term)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Glossary terms must be valid UTF-8", {}};
    }

    std::string normalized =
        case_sensitive ? std::string(source_term) : normalize_case_utf8(source_term);

    if (trie_.empty()) {
        trie_.emplace_back();  // Root node at index 0.
    }

    // Walk/insert along the folded codepoint path of source_term.
    // Both CS and CI rules share the folded path so lookups visit all candidate rules in one pass.
    std::size_t curr_node = 0;
    std::size_t idx = 0;
    while (idx < source_term.size()) {
        const std::uint32_t folded_cp = fold_codepoint(decode_utf8(source_term, idx));
        curr_node = get_or_create_child(curr_node, folded_cp);
    }

    const bool new_has_prefix = contains_token_prefix(target_term);

    for (std::size_t rule_idx : trie_[curr_node].terminal_rules) {
        CompiledRule& existing = rules_[rule_idx];
        if (existing.rule.case_sensitive == case_sensitive &&
            existing.normalized_source == normalized) {
            const bool old_has_prefix = contains_token_prefix(existing.rule.target_term);
            std::string new_source(source_term);
            std::string new_target(target_term);
            existing.rule.source_term = std::move(new_source);
            existing.rule.target_term = std::move(new_target);
            existing.rule.match_whole_word = match_whole_word;
            if (old_has_prefix && !new_has_prefix) {
                --targets_with_token_prefix_;
            } else if (!old_has_prefix && new_has_prefix) {
                ++targets_with_token_prefix_;
            }
            sort_terminal_rules(curr_node);
            return std::monostate{};
        }
    }

    const std::size_t new_rule_idx = rules_.size();
    trie_[curr_node].terminal_rules.reserve(trie_[curr_node].terminal_rules.size() + 1);
    rules_.push_back(CompiledRule{
        GlossaryRule{
            std::string(source_term),
            std::string(target_term),
            case_sensitive,
            match_whole_word,
        },
        std::move(normalized),
    });
    trie_[curr_node].terminal_rules.push_back(new_rule_idx);
    if (new_has_prefix) {
        ++targets_with_token_prefix_;
    }
    sort_terminal_rules(curr_node);
    return std::monostate{};
}

Result<Glossary::MaskedText> Glossary::apply_before_translation(std::string_view text) const {
    return apply_before_translation(text, {});
}

Result<Glossary::MaskedText> Glossary::apply_before_translation(
    std::string_view text, const std::vector<std::string>& skip_tokens) const {
    if (!is_valid_utf8(text)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Input text is not valid UTF-8", {}};
    }
    for (const auto& skip : skip_tokens) {
        if (!is_valid_utf8(skip)) {
            return TranslationError{
                TranslationErrorCode::invalid_utf8, "Glossary skip token is not valid UTF-8", {}};
        }
    }
    if (rules_.empty() || trie_.empty() || text.empty()) {
        return MaskedText{std::string(text), {}};
    }

    SkipTokenTrie skip_trie;
    bool skip_has_token_prefix = false;
    if (!skip_tokens.empty()) {
        skip_trie.build(skip_tokens);
        for (const auto& skip : skip_tokens) {
            if (!skip_has_token_prefix && contains_token_prefix(skip)) {
                skip_has_token_prefix = true;
                break;
            }
        }
    }

    const bool text_has_token_prefix = contains_token_prefix(text);
    const bool any_collision_possible =
        text_has_token_prefix || (targets_with_token_prefix_ > 0) || skip_has_token_prefix;

    std::unordered_set<std::size_t> used_token_ids;
    if (any_collision_possible) {
        if (text_has_token_prefix) {
            collect_existing_glossary_ids(text, used_token_ids);
        }
        if (targets_with_token_prefix_ > 0) {
            for (const auto& compiled : rules_) {
                collect_existing_glossary_ids(compiled.rule.target_term, used_token_ids);
            }
        }
        if (skip_has_token_prefix) {
            for (const auto& skip : skip_tokens) {
                collect_existing_glossary_ids(skip, used_token_ids);
            }
        }
    }

    std::string out;
    std::unordered_map<std::string, std::string> replacements;
    std::size_t next_id = 0;

    constexpr std::size_t kNoRule = std::numeric_limits<std::size_t>::max();
    std::size_t copy_start = 0;
    std::size_t i = 0;
    std::size_t last_skip_end = std::string_view::npos;

    while (i < text.size()) {
        if (!skip_trie.empty()) {
            const std::size_t best_skip_len = skip_trie.longest_match(text, i);
            if (best_skip_len > 0) {
                i += best_skip_len;
                last_skip_end = i;
                continue;
            }
        }

        // First codepoint transition from root (direct O(1) lookup for ASCII).
        const auto b0 = static_cast<unsigned char>(text[i]);
        std::size_t scan_pos = i;
        std::size_t node = 0;
        if (b0 < 0x80) {
            node = root_ascii_[fold_ascii(b0)];
            scan_pos = i + 1;
        } else {
            const std::uint32_t fcp = fold_codepoint(decode_utf8(text, scan_pos));
            if (fcp < root_ascii_.size()) {
                node = root_ascii_[fcp];
            } else {
                node = find_child(trie_[0].children, fcp);
            }
        }

        if (node == 0) {
            i = scan_pos;
            continue;
        }

        const std::size_t first_char_end = scan_pos;
        std::size_t best_rule_idx = kNoRule;
        std::size_t best_matched_len = 0;
        bool left_checked = false;
        bool left_ok = true;

        while (node != 0) {
            const auto& terminals = trie_[node].terminal_rules;
            if (!terminals.empty()) {
                const std::size_t candidate_len = scan_pos - i;
                for (std::size_t rule_idx : terminals) {
                    if (best_rule_idx != kNoRule) {
                        if (candidate_len < best_matched_len) {
                            break;
                        }
                        if (candidate_len == best_matched_len &&
                            !rule_has_higher_priority(rules_[rule_idx], rules_[best_rule_idx])) {
                            // terminal_rules is sorted by descending priority, so no later entry
                            // here can beat best_rule_idx at the same match length.
                            break;
                        }
                    }
                    const CompiledRule& compiled = rules_[rule_idx];
                    if (compiled.rule.case_sensitive &&
                        text.substr(i, candidate_len) != compiled.rule.source_term) {
                        continue;
                    }
                    if (compiled.rule.match_whole_word) {
                        if (!left_checked) {
                            left_checked = true;
                            const bool left_is_skip = (i == last_skip_end);
                            if (!left_is_skip && i > 0 &&
                                is_word_codepoint(decode_utf8_prev(text, i))) {
                                left_ok = false;
                            }
                        }
                        if (!left_ok) {
                            continue;
                        }
                        if (scan_pos < text.size() && !skip_trie.starts_at(text, scan_pos)) {
                            std::size_t after = scan_pos;
                            if (is_word_codepoint(decode_utf8(text, after))) {
                                continue;
                            }
                        }
                    }
                    best_rule_idx = rule_idx;
                    best_matched_len = candidate_len;
                    break;
                }
            }

            if (scan_pos >= text.size() || trie_[node].children.empty() ||
                skip_trie.starts_at(text, scan_pos)) {
                break;
            }
            const auto next_b = static_cast<unsigned char>(text[scan_pos]);
            std::uint32_t next_fcp = 0;
            if (next_b < 0x80) {
                next_fcp = fold_ascii(next_b);
                ++scan_pos;
            } else {
                next_fcp = fold_codepoint(decode_utf8(text, scan_pos));
            }
            node = find_child(trie_[node].children, next_fcp);
        }

        if (best_rule_idx == kNoRule) {
            i = first_char_end;
            continue;
        }

        if (out.empty()) {
            out.reserve(text.size() + 32);
        }
        if (i > copy_start) {
            out.append(text.data() + copy_start, i - copy_start);
        }

        while (!used_token_ids.empty() && used_token_ids.contains(next_id)) {
            ++next_id;
        }
        std::string token = make_glossary_token(next_id++);

        out.append(token);
        replacements.emplace(std::move(token), rules_[best_rule_idx].rule.target_term);
        i += best_matched_len;
        copy_start = i;
    }

    if (replacements.empty()) {
        return MaskedText{std::string(text), {}};
    }
    if (copy_start < text.size()) {
        out.append(text.data() + copy_start, text.size() - copy_start);
    }
    return MaskedText{std::move(out), std::move(replacements)};
}

Result<std::string> Glossary::restore_after_translation(
    std::string_view translated_text,
    const std::unordered_map<std::string, std::string>& replacements) const {
    if (!is_valid_utf8(translated_text)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Translated text is not valid UTF-8", {}};
    }
    if (replacements.empty()) {
        return std::string(translated_text);
    }

    std::string result;
    result.reserve(translated_text.size());
    std::unordered_set<std::string_view> seen_tokens;
    seen_tokens.reserve(replacements.size());
    std::string lookup_buf;
    lookup_buf.reserve(32);

    std::size_t pos = 0;
    while (pos < translated_text.size()) {
        const std::size_t hit = translated_text.find(kGlossaryTokenPrefix, pos);
        if (hit == std::string_view::npos) {
            result.append(translated_text.substr(pos));
            break;
        }
        result.append(translated_text.substr(pos, hit - pos));

        const std::size_t num_start = hit + kGlossaryTokenPrefix.size();
        std::size_t num_end = num_start;
        while (num_end < translated_text.size() && translated_text[num_end] >= '0' &&
               translated_text[num_end] <= '9') {
            ++num_end;
        }
        if (num_end > num_start &&
            translated_text.substr(num_end).starts_with(kGlossaryTokenSuffix)) {
            const std::size_t token_end = num_end + kGlossaryTokenSuffix.size();
            lookup_buf.assign(translated_text.data() + hit, token_end - hit);
            const auto rep_it = replacements.find(lookup_buf);
            if (rep_it != replacements.end()) {
                if (!seen_tokens.insert(rep_it->first).second) {
                    return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                            "Duplicate glossary placeholder in translated output",
                                            {}};
                }
                result.append(rep_it->second);
                pos = token_end;
                continue;
            }
        }

        result.push_back(translated_text[hit]);
        pos = hit + 1;
    }

    if (seen_tokens.size() != replacements.size()) {
        return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                "Missing glossary placeholder in translated output",
                                {}};
    }
    return result;
}

}  // namespace breezly
