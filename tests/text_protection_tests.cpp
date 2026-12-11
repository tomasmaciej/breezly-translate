#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "breezly_translate/text/glossary.hpp"
#include "breezly_translate/text/placeholder_protection.hpp"

using namespace breezly_translate;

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

    // Simulate backend translating surrounding words while preserving tokens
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

}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"glossary_basic_and_restoration", glossary_basic_and_restoration},
        {"glossary_corruption_and_validation", glossary_corruption_and_validation},
        {"placeholder_kinds_and_restoration", placeholder_kinds_and_restoration},
        {"placeholder_corruption_detection", placeholder_corruption_detection},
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
