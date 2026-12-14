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
