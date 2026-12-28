#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "breezly/text/glossary.hpp"
#include "breezly/text/placeholder_protection.hpp"

using namespace breezly;

#define CHECK(expr)                          \
    do {                                     \
        if (!(expr)) {                       \
            throw std::runtime_error(#expr); \
        }                                    \
    } while (false)

namespace {

template <typename T>
void expect_error(const Result<T>& result, TranslationErrorCode code) {
    CHECK(!result);
    CHECK(result.error().code == code);
}

void glossary_basic_and_restoration() {
    Glossary glossary({"en", "pl"});
    CHECK(glossary.languages() == (LanguagePair{"en", "pl"}));
    CHECK(glossary.empty());
    CHECK(glossary.add_rule("Mana Potion", "Mikstura Many"));
    CHECK(glossary.add_rule("Mana", "Mana"));
    CHECK(glossary.size() == 2);

    auto masked = glossary.apply_before_translation("Drink Mana Potion and restore Mana.");
    CHECK(masked);
    CHECK(masked.value().text.find("Mana Potion") == std::string::npos);
    CHECK(masked.value().text.find("Mikstura Many") == std::string::npos);

    // Simulate engine translating surrounding words while preserving tokens
    std::string simulated_output = masked.value().text;
    const std::size_t pos = simulated_output.find("Drink ");
    if (pos != std::string::npos) {
        simulated_output.replace(pos, 6, "Wypij ");
    }

    auto restored =
        glossary.restore_after_translation(simulated_output, masked.value().replacements);
    CHECK(restored);
    CHECK(restored.value() == "Wypij Mikstura Many and restore Mana.");
}

void glossary_corruption_and_validation() {
    expect_error(Glossary().add_rule("", "Target"), TranslationErrorCode::invalid_argument);
    expect_error(Glossary().add_rule("Source", ""), TranslationErrorCode::invalid_argument);
    expect_error(Glossary().add_rule("\xFF", "Target"), TranslationErrorCode::invalid_utf8);

    Glossary glossary({"en", "pl"});
    CHECK(glossary.add_rule("Guild", "Gildia"));
    auto masked = glossary.apply_before_translation("Join the Guild.");
    CHECK(masked);

    // Missing token -> placeholder_corrupted
    expect_error(
        glossary.restore_after_translation("Dołącz do gildii.", masked.value().replacements),
        TranslationErrorCode::placeholder_corrupted);

    // Duplicate token -> placeholder_corrupted
    std::string duplicated = masked.value().text + " " + masked.value().text;
    expect_error(glossary.restore_after_translation(duplicated, masked.value().replacements),
                 TranslationErrorCode::placeholder_corrupted);
}

void placeholder_kinds_and_restoration() {
    PlaceholderProtector protector;
    const std::string input =
        "Talk to {player_name} at NPC_001 <br/> `attack()` https://example.com/wiki.";
    auto prot = protector.protect(input);
    CHECK(prot);
    CHECK(prot.value().spans.size() == 5);
    CHECK(prot.value().text.find("{player_name}") == std::string::npos);
    CHECK(prot.value().text.find("NPC_001") == std::string::npos);
    CHECK(prot.value().text.find("<br/>") == std::string::npos);
    CHECK(prot.value().text.find("`attack()`") == std::string::npos);
    CHECK(prot.value().text.find("https://example.com/wiki") == std::string::npos);

    auto restored = protector.restore(prot.value().text, prot.value().spans);
    CHECK(restored);
    CHECK(restored.value() == input);
}

void placeholder_corruption_detection() {
    PlaceholderProtector protector;
    auto prot = protector.protect("Hello {user_name}!");
    CHECK(prot);

    // Corrupted/removed placeholder
    expect_error(protector.restore("Witaj !", prot.value().spans),
                 TranslationErrorCode::placeholder_corrupted);

    // Duplicated placeholder
    std::string dup = prot.value().text + " " + prot.value().spans[0].token;
    expect_error(protector.restore(dup, prot.value().spans),
                 TranslationErrorCode::placeholder_corrupted);
}

void glossary_case_whole_word_and_collision() {
    Glossary g({"en", "pl"});
    CHECK(g.add_rule("mana", "ManaLower", false));
    CHECK(g.add_rule("MANA", "ManaUpdated", false));
    CHECK(g.size() == 1);

    auto m1 = g.apply_before_translation("Use mana and MANA.");
    CHECK(m1);
    auto r1 = g.restore_after_translation(m1.value().text, m1.value().replacements);
    CHECK(r1 && r1.value() == "Use ManaUpdated and ManaUpdated.");

    // Whole-word matching prevents corrupting substrings ("HP" inside "PHP", "Mana" inside
    // "Manager")
    Glossary word_g({"en", "pl"});
    CHECK(word_g.add_rule("HP", "PŻ", true, true));
    CHECK(word_g.add_rule("Mana", "ManaPL", true, true));
    auto m2 = word_g.apply_before_translation("PHP Manager has 50 HP and Mana.");
    CHECK(m2);
    auto r2 = word_g.restore_after_translation(m2.value().text, m2.value().replacements);
    CHECK(r2 && r2.value() == "PHP Manager has 50 PŻ and ManaPL.");

    // Target term containing placeholder-like syntax must not trigger false corruption or
    // re-expansion
    Glossary coll_g({"en", "pl"});
    CHECK(coll_g.add_rule("A", "__BREEZLY_GLOSSARY_1__", true));
    CHECK(coll_g.add_rule("B", "FinalB", true));
    auto m3 = coll_g.apply_before_translation("A and B");
    CHECK(m3);
    auto r3 = coll_g.restore_after_translation(m3.value().text, m3.value().replacements);
    CHECK(r3 && r3.value() == "__BREEZLY_GLOSSARY_1__ and FinalB");
}

void placeholder_edge_cases() {
    // Overlapping custom_literals must match longest-first regardless of insertion order
    PlaceholderProtectionOptions opts;
    opts.custom_literals = {"Foo", "FooBar"};
    PlaceholderProtector protector(opts);

    const std::string input =
        "FooBar and Foo at https://en.wikipedia.org/wiki/C_(programming_language). "
        "if x <a and y > b <span data-x=\"1>2\">ok</span> `` ```code``` `fn()`";
    auto prot = protector.protect(input);
    CHECK(prot);
    // FooBar, Foo, Wikipedia URL (balanced parens), <span data-x="1>2">, </span>, `fn()` = 6 spans
    CHECK(prot.value().spans.size() == 6);
    CHECK(prot.value().spans[0].original == "FooBar");
    CHECK(prot.value().spans[2].original ==
          "https://en.wikipedia.org/wiki/C_(programming_language)");
    CHECK(prot.value().spans[3].original == "<span data-x=\"1>2\">");
    CHECK(prot.value().text.find("if x <a and y > b") != std::string::npos);
    CHECK(prot.value().text.find("```code```") != std::string::npos);

    auto restored = protector.restore(prot.value().text, prot.value().spans);
    CHECK(restored && restored.value() == input);

    // URL inside braces must not swallow unmatched closing '}', while balanced braces stay
    PlaceholderProtectionOptions url_only;
    url_only.protect_braced_variables = false;
    PlaceholderProtector url_prot(url_only);
    auto braced_url = url_prot.protect("{https://example.com/a/{id}}");
    CHECK(braced_url && braced_url.value().spans.size() == 1);
    CHECK(braced_url.value().spans[0].original == "https://example.com/a/{id}");
}

void glossary_multibyte_utf8_and_overlapping_prefix() {
    // Critical ASan regression (BRZ-21 / AUD2-001): multi-byte UTF-8 inputs ending in 2-, 3-,
    // and 4-byte codepoints with case-insensitive rules must never read past end of buffer.
    Glossary g({"pl", "en"});
    CHECK(g.add_rule("mana", "ManaTarget", false));
    CHECK(g.add_rule("İstanbul", "Istanbul", false));
    CHECK(g.add_rule("Київ", "Kyiv", false));
    CHECK(g.add_rule("Європа", "Europe", false));
    CHECK(g.add_rule("Ґрунт", "Soil", false));

    for (std::string_view sample : {"ł", "Cześć", "日本語", "🌍", "Cześć 日本語 🌍"}) {
        // Allocate exact-size heap string so ASan catches any 1-byte over-read.
        std::string heap_input(sample);
        auto masked = g.apply_before_translation(heap_input);
        CHECK(masked);
        auto restored =
            g.restore_after_translation(masked.value().text, masked.value().replacements);
        CHECK(restored && restored.value() == sample);
    }

    // Turkish dotted İ (U+0130) and Ukrainian Cyrillic (Є, І, Ї, Ґ) case-insensitive folding
    auto m_tr = g.apply_before_translation("istanbul and İSTANBUL");
    CHECK(m_tr);
    auto r_tr = g.restore_after_translation(m_tr.value().text, m_tr.value().replacements);
    CHECK(r_tr && r_tr.value() == "Istanbul and Istanbul");

    auto m_uk = g.apply_before_translation("київ, європа, ґрунт");
    CHECK(m_uk);
    auto r_uk = g.restore_after_translation(m_uk.value().text, m_uk.value().replacements);
    CHECK(r_uk && r_uk.value() == "Kyiv, Europe, Soil");

    // Overlapping prefix regression (BRZ-23): "__BREEZLY_GLOSSARYX" ->
    // "__BREEZLY_GLOSSARY__BREEZLY_GLOSSARY_0__"
    Glossary g_overlap({"en", "pl"});
    CHECK(g_overlap.add_rule("X", "Y", true));
    auto m_ov = g_overlap.apply_before_translation("__BREEZLY_GLOSSARYX");
    CHECK(m_ov);
    auto r_ov = g_overlap.restore_after_translation(m_ov.value().text, m_ov.value().replacements);
    CHECK(r_ov && r_ov.value() == "__BREEZLY_GLOSSARYY");
}

void placeholder_boolean_html_and_overlapping_prefix() {
    PlaceholderProtector protector;

    // Overlapping prefix regression (BRZ-23): "__BREEZLY_PH{user}"
    const std::string ov_input = "__BREEZLY_PH{user}";
    auto ov_prot = protector.protect(ov_input);
    CHECK(ov_prot && ov_prot.value().spans.size() == 1);
    auto ov_restored = protector.restore(ov_prot.value().text, ov_prot.value().spans);
    CHECK(ov_restored && ov_restored.value() == ov_input);

    // Boolean HTML attributes must be protected while prose "if x <a and y > b" is
    // skipped
    const std::string html_input =
        "<input disabled> <script async> <details open> if x <a and y > b";
    auto html_prot = protector.protect(html_input);
    CHECK(html_prot && html_prot.value().spans.size() == 3);
    CHECK(html_prot.value().text.find("if x <a and y > b") != std::string::npos);
    auto html_restored = protector.restore(html_prot.value().text, html_prot.value().spans);
    CHECK(html_restored && html_restored.value() == html_input);
}

void glossary_trie_priority_updates_and_copy() {
    Glossary g({"en", "pl"});
    // Same folded path with 3 distinct rules: CS "Mana", CS "mana", CI "MANA"
    CHECK(g.add_rule("Mana", "ManaCS", true, true));
    CHECK(g.add_rule("mana", "manaCS", true, true));
    CHECK(g.add_rule("MANA", "ManaCI", false, false));
    // Longer prefix rule that can fail whole-word while shorter CI rule succeeds
    CHECK(g.add_rule("Mana Potion", "MiksturaMany", false, true));
    // Add 200 additional rules sharing the same prefix to exercise branching trie nodes
    for (int i = 0; i < 200; ++i) {
        CHECK(g.add_rule("TermKey" + std::to_string(i), "Cel" + std::to_string(i), false, true));
    }
    CHECK(g.size() == 204);

    auto m1 = g.apply_before_translation("Mana mana MaNa Mana Potion Mana PotionX TermKey199");
    CHECK(m1);
    auto r1 = g.restore_after_translation(m1.value().text, m1.value().replacements);
    CHECK(r1 && r1.value() == "ManaCS manaCS ManaCI MiksturaMany ManaCS PotionX Cel199");

    // Token-prefix collision flag must stay accurate across rule updates (on -> off -> on)
    CHECK(g.add_rule("A", "__BREEZLY_GLOSSARY_0__", true, true));
    auto m2 = g.apply_before_translation("A and Mana");
    CHECK(m2);
    auto r2 = g.restore_after_translation(m2.value().text, m2.value().replacements);
    CHECK(r2 && r2.value() == "__BREEZLY_GLOSSARY_0__ and ManaCS");

    CHECK(g.add_rule("A", "NormalA", true, true));
    auto m3 = g.apply_before_translation("A and Mana");
    CHECK(m3);
    auto r3 = g.restore_after_translation(m3.value().text, m3.value().replacements);
    CHECK(r3 && r3.value() == "NormalA and ManaCS");

    // Copy snapshot (as used by C ABI) must stay independent and valid after mutating original
    Glossary snapshot = g;
    CHECK(g.add_rule("TermKey199", "Zmieniony199", false, true));
    auto m_snap = snapshot.apply_before_translation("TermKey199");
    CHECK(m_snap);
    auto r_snap =
        snapshot.restore_after_translation(m_snap.value().text, m_snap.value().replacements);
    CHECK(r_snap && r_snap.value() == "Cel199");

    auto m_orig = g.apply_before_translation("TermKey199");
    CHECK(m_orig);
    auto r_orig = g.restore_after_translation(m_orig.value().text, m_orig.value().replacements);
    CHECK(r_orig && r_orig.value() == "Zmieniony199");
}

void placeholder_printf_positional_double_brace_and_scaling() {
    PlaceholderProtector protector;

    const std::string fmt_in =
        "Hello %s, score %1$d (%02x, %.2f), rank {0}/{1:d}, items {{count}} ({{0}})!";
    auto prot = protector.protect(fmt_in);
    CHECK(prot && prot.value().spans.size() == 8);
    CHECK(prot.value().spans[0].original == "%s" &&
          prot.value().spans[0].kind == PlaceholderKind::printf_spec);
    CHECK(prot.value().spans[1].original == "%1$d");
    CHECK(prot.value().spans[2].original == "%02x");
    CHECK(prot.value().spans[3].original == "%.2f");
    CHECK(prot.value().spans[4].original == "{0}" &&
          prot.value().spans[4].kind == PlaceholderKind::braced_variable);
    CHECK(prot.value().spans[5].original == "{1:d}");
    CHECK(prot.value().spans[6].original == "{{count}}");
    CHECK(prot.value().spans[7].original == "{{0}}");
    auto restored = protector.restore(prot.value().text, prot.value().spans);
    CHECK(restored && restored.value() == fmt_in);

    const std::string prose =
        "50% discount, 50%off, 100%, %score, %%s, {}, {{bad}, {bad}}, foohttps://bar, żNPC_001";
    auto prose_prot = protector.protect(prose);
    CHECK(prose_prot && prose_prot.value().spans.empty());

    // R2-08: escaped "%%" immediately before "%s" / "%d" must still protect the specifier
    {
        const std::string esc_in = "Rate %%%s and 100%%%d done";
        auto esc_prot = protector.protect(esc_in);
        CHECK(esc_prot && esc_prot.value().spans.size() == 2);
        CHECK(esc_prot.value().spans[0].original == "%s");
        CHECK(esc_prot.value().spans[1].original == "%d");
        auto esc_rest = protector.restore(esc_prot.value().text, esc_prot.value().spans);
        CHECK(esc_rest && esc_rest.value() == esc_in);
    }

    // N2: 1-byte prefix overlap ("__BREEZLY_PH__BREEZLY_PH_0__ {hero}") must not collide
    {
        const std::string ov = "__BREEZLY_PH__BREEZLY_PH_0__ {hero}";
        auto ov_prot = protector.protect(ov);
        CHECK(ov_prot && ov_prot.value().spans.size() == 1);
        CHECK(ov_prot.value().spans[0].token == "__BREEZLY_PH_1__");
        auto ov_rest = protector.restore(ov_prot.value().text, ov_prot.value().spans);
        CHECK(ov_rest && ov_rest.value() == ov);

        const std::string adj = "__BREEZLY_PH_0__BREEZLY_PH_1__ {hero}";
        auto adj_prot = protector.protect(adj);
        CHECK(adj_prot && adj_prot.value().spans.size() == 1);
        CHECK(adj_prot.value().spans[0].token == "__BREEZLY_PH_2__");
        auto adj_rest = protector.restore(adj_prot.value().text, adj_prot.value().spans);
        CHECK(adj_rest && adj_rest.value() == adj);
    }

    auto url_prot = protector.protect("Visit HTTPS://Example.COM/wiki.");
    CHECK(url_prot && url_prot.value().spans.size() == 1);
    CHECK(url_prot.value().spans[0].original == "HTTPS://Example.COM/wiki");

    std::string many = "__BREEZLY_PH_0__ __BREEZLY_PH_1__ ";
    many.reserve(40000);
    for (int i = 0; i < 4000; ++i) {
        many += "{x} ";
    }
    auto many_prot = protector.protect(many);
    CHECK(many_prot && many_prot.value().spans.size() == 4000);
    CHECK(many_prot.value().spans[0].token == "__BREEZLY_PH_2__");
    auto many_rest = protector.restore(many_prot.value().text, many_prot.value().spans);
    CHECK(many_rest && many_rest.value() == many);
}

void glossary_skip_boundary_and_multibyte_longest_match() {
    Glossary g1({"en", "pl"});
    CHECK(g1.add_rule("Player_", "Gracz", true, false));
    const std::vector<std::string> skips = {"__BREEZLY_PH_0__"};
    auto m1 = g1.apply_before_translation("Player__BREEZLY_PH_0__", skips);
    CHECK(m1 && m1.value().replacements.empty());
    CHECK(m1.value().text == "Player__BREEZLY_PH_0__");

    Glossary g_sz({"de", "en"});
    CHECK(g_sz.add_rule("ẞẞ", "SHORT", true, false));
    CHECK(g_sz.add_rule("ßßa", "LONG", false, false));
    auto m_sz = g_sz.apply_before_translation("ẞẞa");
    CHECK(m_sz);
    auto r_sz = g_sz.restore_after_translation(m_sz.value().text, m_sz.value().replacements);
    CHECK(r_sz && r_sz.value() == "LONG");

    Glossary g_tr({"tr", "en"});
    CHECK(g_tr.add_rule("İ", "SHORT", true, false));
    CHECK(g_tr.add_rule("ia", "LONG", false, false));
    auto m_tr = g_tr.apply_before_translation("İa");
    CHECK(m_tr);
    auto r_tr = g_tr.restore_after_translation(m_tr.value().text, m_tr.value().replacements);
    CHECK(r_tr && r_tr.value() == "LONG");

    Glossary g_col({"en", "pl"});
    CHECK(g_col.add_rule("HP", "PŻ", true, true));
    auto m_col = g_col.apply_before_translation("__BREEZLY_GLOSSARY_0__ HP");
    CHECK(m_col && m_col.value().text == "__BREEZLY_GLOSSARY_0__ __BREEZLY_GLOSSARY_1__");
    auto r_col = g_col.restore_after_translation(m_col.value().text, m_col.value().replacements);
    CHECK(r_col && r_col.value() == "__BREEZLY_GLOSSARY_0__ PŻ");

    // N2: 1-byte prefix overlap in glossary ("__BREEZLY_GLOSSARY__BREEZLY_GLOSSARY_0__ HP")
    auto m_ov = g_col.apply_before_translation("__BREEZLY_GLOSSARY__BREEZLY_GLOSSARY_0__ HP");
    CHECK(m_ov &&
          m_ov.value().text == "__BREEZLY_GLOSSARY__BREEZLY_GLOSSARY_0__ __BREEZLY_GLOSSARY_1__");
    auto r_ov = g_col.restore_after_translation(m_ov.value().text, m_ov.value().replacements);
    CHECK(r_ov && r_ov.value() == "__BREEZLY_GLOSSARY__BREEZLY_GLOSSARY_0__ PŻ");
}

void placeholder_html_adversarial_linear_time() {
    // repeated unclosed HTML tag prefixes must finish in linear time.
    PlaceholderProtector protector;
    std::string adv;
    adv.reserve(25000 * 8);
    for (int i = 0; i < 25000; ++i) {
        adv.append("<a b='a ");
    }

    const auto start = std::chrono::steady_clock::now();
    auto prot = protector.protect(adv);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count();
    CHECK(prot);
    CHECK(prot.value().spans.empty());
    CHECK(prot.value().text == adv);
    CHECK(elapsed_ms < 15000);
}

void glossary_many_placeholders_linear_time() {
    // 25,000 placeholders sharing prefix "__BREEZLY_PH_" must not trigger
    // O(P^2) skip-token scanning in Glossary::apply_before_translation().
    PlaceholderProtector protector;
    std::string input;
    input.reserve(25000 * 4 + 16);
    for (int i = 0; i < 25000; ++i) {
        input.append("{a} ");
    }
    input.append("Mana");

    auto prot = protector.protect(input);
    CHECK(prot && prot.value().spans.size() == 25000);

    std::vector<std::string> skip_tokens;
    skip_tokens.reserve(prot.value().spans.size());
    for (const auto& sp : prot.value().spans) {
        skip_tokens.push_back(sp.token);
    }

    Glossary glossary({"en", "pl"});
    CHECK(glossary.add_rule("Mana", "ManaPL", true, true));
    CHECK(glossary.add_rule("_BREEZLY_", "SHOULD_NOT_MATCH", true, false));

    const auto start = std::chrono::steady_clock::now();
    auto masked = glossary.apply_before_translation(prot.value().text, skip_tokens);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count();
    CHECK(masked);
    CHECK(masked.value().replacements.size() == 1);
    CHECK(elapsed_ms < 15000);

    auto restored_g =
        glossary.restore_after_translation(masked.value().text, masked.value().replacements);
    CHECK(restored_g);
    auto restored_p = protector.restore(restored_g.value(), prot.value().spans);
    CHECK(restored_p && restored_p.value().ends_with("ManaPL"));
}

void glossary_nfd_combining_whole_word() {
    // NFD combining diacritical mark (U+0301) is part of the word, so
    // whole-word rule "cafe" must not match prefix of "cafe\xCC\x81".
    Glossary g({"fr", "en"});
    CHECK(g.add_rule("cafe", "coffee", true, true));

    const std::string nfd = "cafe\xCC\x81 and cafe.";
    auto masked = g.apply_before_translation(nfd);
    CHECK(masked && masked.value().replacements.size() == 1);
    auto restored = g.restore_after_translation(masked.value().text, masked.value().replacements);
    CHECK(restored && restored.value() == "cafe\xCC\x81 and coffee.");
}

void placeholder_and_glossary_prefix_adjacent_no_corruption() {
    // input containing "<prefix><digits>" (with 0 or 1 trailing '_')
    // directly before a protected span or glossary term must never corrupt round-trip restoration.
    PlaceholderProtector protector;
    for (std::string_view sample : {
             "__BREEZLY_PH_0{x}",
             "__BREEZLY_PH_0_{x}",
             "__BREEZLY_PH_00{x}",
             "__BREEZLY_PH_0{a}__BREEZLY_PH_1_{b}",
             "prefix __BREEZLY_PH_0{hero} suffix",
         }) {
        auto prot = protector.protect(sample);
        CHECK(prot && !prot.value().spans.empty());
        auto restored = protector.restore(prot.value().text, prot.value().spans);
        CHECK(restored);
        CHECK(restored.value() == sample);
    }

    Glossary g({"en", "pl"});
    CHECK(g.add_rule("Mana", "ManaPL", true, false));
    for (const auto& [input, expected] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"__BREEZLY_GLOSSARY_0Mana", "__BREEZLY_GLOSSARY_0ManaPL"},
             {"__BREEZLY_GLOSSARY_0_Mana", "__BREEZLY_GLOSSARY_0_ManaPL"},
             {"__BREEZLY_GLOSSARY_00Mana", "__BREEZLY_GLOSSARY_00ManaPL"},
             {"__BREEZLY_GLOSSARY_0Mana __BREEZLY_GLOSSARY_1_Mana",
              "__BREEZLY_GLOSSARY_0ManaPL __BREEZLY_GLOSSARY_1_ManaPL"},
         }) {
        auto masked = g.apply_before_translation(input);
        CHECK(masked && !masked.value().replacements.empty());
        auto restored =
            g.restore_after_translation(masked.value().text, masked.value().replacements);
        CHECK(restored);
        CHECK(restored.value() == expected);
    }
}

void placeholder_many_custom_literals_linear_time() {
    // hundreds of custom literals on a large input must run in O(N) via
    // CustomLiteralTrie without O(N*L) slowdown, preserving longest-match semantics.
    PlaceholderProtectionOptions opts;
    opts.custom_literals.reserve(502);
    for (int i = 0; i < 500; ++i) {
        opts.custom_literals.push_back("QUEST_KEY_" + std::to_string(i));
    }
    opts.custom_literals.push_back("HeroName");
    opts.custom_literals.push_back("HeroNameEx");
    PlaceholderProtector protector(opts);

    std::string input;
    input.reserve(100000);
    for (int i = 0; i < 2000; ++i) {
        input.append("Regular dialogue text without matches. ");
    }
    input.append("Meet HeroNameEx and QUEST_KEY_499 today.");

    const auto start = std::chrono::steady_clock::now();
    auto prot = protector.protect(input);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count();
    CHECK(prot);
    CHECK(prot.value().spans.size() == 2);
    CHECK(prot.value().spans[0].original == "HeroNameEx");
    CHECK(prot.value().spans[1].original == "QUEST_KEY_499");
    CHECK(elapsed_ms < 15000);

    auto restored = protector.restore(prot.value().text, prot.value().spans);
    CHECK(restored && restored.value() == input);
}

void glossary_greek_romanian_vietnamese_case_folding() {
    // case-insensitive folding for Greek, Romanian, and Vietnamese.
    Glossary g({"el", "en"});
    CHECK(g.add_rule("Αθήνα", "Athens", false, true));
    CHECK(g.add_rule("Știință", "Science", false, true));
    CHECK(g.add_rule("Việt", "Viet", false, true));

    auto masked = g.apply_before_translation("αθήνα, știință, VIỆT");
    CHECK(masked && masked.value().replacements.size() == 3);
    auto restored = g.restore_after_translation(masked.value().text, masked.value().replacements);
    CHECK(restored && restored.value() == "Athens, Science, Viet");
}

void glossary_script_punctuation_and_final_sigma() {
    // Arabic (، ؛ ؟ ۔), Greek (; ·), and Hebrew (־ ׃) punctuation must
    // act as word boundaries for match_whole_word rules.
    Glossary ar_g({"ar", "en"});
    CHECK(ar_g.add_rule("العالم", "World", true, true));
    auto ar_m = ar_g.apply_before_translation("مرحبا، العالم؟");
    CHECK(ar_m && ar_m.value().replacements.size() == 1);
    auto ar_r = ar_g.restore_after_translation(ar_m.value().text, ar_m.value().replacements);
    CHECK(ar_r && ar_r.value() == "مرحبا، World؟");

    Glossary el_g({"el", "en"});
    CHECK(el_g.add_rule("Καλημέρα", "Morning", true, true));
    // Greek final sigma ς folds to σ for case-insensitive rules.
    CHECK(el_g.add_rule("Κόσμος", "World", false, true));
    auto el_m = el_g.apply_before_translation("Καλημέρα\u037E ΚΌΣΜΟΣ\u0387");
    CHECK(el_m && el_m.value().replacements.size() == 2);
    auto el_r = el_g.restore_after_translation(el_m.value().text, el_m.value().replacements);
    CHECK(el_r && el_r.value() == "Morning\u037E World\u0387");

    Glossary he_g({"he", "en"});
    CHECK(he_g.add_rule("שלום", "Peace", true, true));
    auto he_m = he_g.apply_before_translation("שלום\u05BEעולם\u05C3");
    CHECK(he_m && he_m.value().replacements.size() == 1);
    auto he_r = he_g.restore_after_translation(he_m.value().text, he_m.value().replacements);
    CHECK(he_r && he_r.value() == "Peace\u05BEעולם\u05C3");
}

void placeholder_unicode_right_and_left_boundaries() {
    // identifier and printf boundaries must be symmetric for non-ASCII
    // Unicode word characters on both left and right sides.
    PlaceholderProtector protector;
    const std::string glued = "żNPC_001 NPC_001ż cóż%d %są سلام%s 한글NPC_001";
    auto prot_glued = protector.protect(glued);
    CHECK(prot_glued && prot_glued.value().spans.empty());

    const std::string separated = "ż NPC_001 ż, cóż %d %s ą، %s";
    auto prot_sep = protector.protect(separated);
    CHECK(prot_sep && prot_sep.value().spans.size() == 4);
    CHECK(prot_sep.value().spans[0].original == "NPC_001");
    CHECK(prot_sep.value().spans[1].original == "%d");
    CHECK(prot_sep.value().spans[2].original == "%s");
    auto restored = protector.restore(prot_sep.value().text, prot_sep.value().spans);
    CHECK(restored && restored.value() == separated);

    // URLs adjacent to CJK punctuation, CJK prose, or IPv6 brackets must preserve boundaries.
    for (const auto& [sample, expected_url] :
         std::vector<std::pair<std::string_view, std::string_view>>{
             {"请访问https://example.com。谢谢", "https://example.com"},
             {"请访问https://example.com查看详情。", "https://example.com"},
             {"https://example.comをご覧ください。", "https://example.com"},
             {"Connect to http://[::1].", "http://[::1]"},
             {"[See http://[::1]:8080/api]", "http://[::1]:8080/api"},
         }) {
        auto prot_u = protector.protect(sample);
        CHECK(prot_u && prot_u.value().spans.size() == 1);
        CHECK(prot_u.value().spans[0].original == expected_url);
        auto rest_u = protector.restore(prot_u.value().text, prot_u.value().spans);
        CHECK(rest_u && rest_u.value() == sample);
    }

    // Case-sensitive rules must take precedence over case-insensitive rules even when multi-byte
    // case folding makes the CI source term longer in UTF-8 bytes ("STRAẞE" 8B vs "straße" 7B).
    Glossary sz_g({"de", "en"});
    CHECK(sz_g.add_rule("STRAẞE", "CI_STREET", false, false));
    CHECK(sz_g.add_rule("straße", "CS_STREET", true, false));
    auto sz_m = sz_g.apply_before_translation("straße und STRAẞE");
    CHECK(sz_m);
    auto sz_r = sz_g.restore_after_translation(sz_m.value().text, sz_m.value().replacements);
    CHECK(sz_r && sz_r.value() == "CS_STREET und CI_STREET");

    Glossary tr_g({"tr", "en"});
    CHECK(tr_g.add_rule("İ", "CI_I", false, false));
    CHECK(tr_g.add_rule("i", "CS_I", true, false));
    auto tr_m = tr_g.apply_before_translation("i İ");
    CHECK(tr_m);
    auto tr_r = tr_g.restore_after_translation(tr_m.value().text, tr_m.value().replacements);
    CHECK(tr_r && tr_r.value() == "CS_I CI_I");

    // Invalid UTF-8 in skip_tokens must be rejected cleanly.
    expect_error(sz_g.apply_before_translation("straße", {std::string("\xC3")}),
                 TranslationErrorCode::invalid_utf8);
}

}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"glossary_basic_and_restoration", glossary_basic_and_restoration},
        {"glossary_corruption_and_validation", glossary_corruption_and_validation},
        {"placeholder_kinds_and_restoration", placeholder_kinds_and_restoration},
        {"placeholder_corruption_detection", placeholder_corruption_detection},
        {"glossary_case_whole_word_and_collision", glossary_case_whole_word_and_collision},
        {"placeholder_edge_cases", placeholder_edge_cases},
        {"glossary_multibyte_utf8_and_overlapping_prefix",
         glossary_multibyte_utf8_and_overlapping_prefix},
        {"placeholder_boolean_html_and_overlapping_prefix",
         placeholder_boolean_html_and_overlapping_prefix},
        {"glossary_trie_priority_updates_and_copy", glossary_trie_priority_updates_and_copy},
        {"placeholder_printf_positional_double_brace_and_scaling",
         placeholder_printf_positional_double_brace_and_scaling},
        {"glossary_skip_boundary_and_multibyte_longest_match",
         glossary_skip_boundary_and_multibyte_longest_match},
        {"placeholder_html_adversarial_linear_time", placeholder_html_adversarial_linear_time},
        {"glossary_many_placeholders_linear_time", glossary_many_placeholders_linear_time},
        {"glossary_nfd_combining_whole_word", glossary_nfd_combining_whole_word},
        {"placeholder_and_glossary_prefix_adjacent_no_corruption",
         placeholder_and_glossary_prefix_adjacent_no_corruption},
        {"placeholder_many_custom_literals_linear_time",
         placeholder_many_custom_literals_linear_time},
        {"glossary_greek_romanian_vietnamese_case_folding",
         glossary_greek_romanian_vietnamese_case_folding},
        {"glossary_script_punctuation_and_final_sigma",
         glossary_script_punctuation_and_final_sigma},
        {"placeholder_unicode_right_and_left_boundaries",
         placeholder_unicode_right_and_left_boundaries},
    };
    if (argc != 2) {
        return 2;
    }
    for (const auto& [name, run] : tests) {
        if (name == argv[1]) {
            try {
                run();
                return 0;
            } catch (const std::exception& e) {
                std::cerr << name << ": " << e.what() << '\n';
                return 1;
            }
        }
    }
    return 2;
}
