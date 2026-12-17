#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "breezly/language/language_detector.hpp"
#include "breezly/translator.hpp"
#include "support/mock_engine.hpp"

using namespace breezly;
using breezly::test::MockEngine;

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

void detect_scripts() {
    HeuristicLanguageDetector detector;

    const auto ja = detector.detect("こんにちは、世界！今日はいい天気ですね。");
    CHECK(ja && ja.value().language == "ja" && ja.value().is_reliable);

    const auto zh = detector.detect("今天天气很好，我们去公园吧。");
    CHECK(zh && zh.value().language == "zh" && zh.value().is_reliable);

    const auto ko = detector.detect("안녕하세요, 반갑습니다!");
    CHECK(ko && ko.value().language == "ko" && ko.value().is_reliable);

    const auto uk = detector.detect("Привіт, як твої справи? Це українська мова.");
    CHECK(uk && uk.value().language == "uk" && uk.value().is_reliable);

    const auto ru = detector.detect("Привет, как дела? Это русский язык.");
    CHECK(ru && ru.value().language == "ru" && ru.value().is_reliable);

    const auto el = detector.detect("Καλημέρα, τι κάνεις;");
    CHECK(el && el.value().language == "el" && el.value().is_reliable);

    const auto ar = detector.detect("مرحبا بالعالم");
    CHECK(ar && ar.value().language == "ar" && ar.value().is_reliable);
}

void detect_latin_languages() {
    HeuristicLanguageDetector detector;

    const auto pl = detector.detect("Dzień dobry, czy możesz przetłumaczyć ten tekst na polski?");
    CHECK(pl && pl.value().language == "pl" && pl.value().is_reliable);

    const auto en = detector.detect("Hello world, please translate this sentence with care.");
    CHECK(en && en.value().language == "en" && en.value().is_reliable);

    const auto de = detector.detect("Guten Morgen, das ist eine sehr gute Übersetzung.");
    CHECK(de && de.value().language == "de" && de.value().is_reliable);

    const auto fr = detector.detect("Bonjour tout le monde, merci pour votre aide aujourd'hui.");
    CHECK(fr && fr.value().language == "fr" && fr.value().is_reliable);

    const auto es = detector.detect("¡Hola! Muchas gracias por tu ayuda con este texto.");
    CHECK(es && es.value().language == "es" && es.value().is_reliable);

    const auto it = detector.detect("Buongiorno a tutti, grazie mille per questo aiuto.");
    CHECK(it && it.value().language == "it" && it.value().is_reliable);

    const auto pt = detector.detect("Olá, muito obrigado pela sua ajuda com a tradução.");
    CHECK(pt && pt.value().language == "pt" && pt.value().is_reliable);
}

void detect_validation_and_undetermined() {
    HeuristicLanguageDetector detector;

    expect_error(detector.detect("\xC0\xAF"), TranslationErrorCode::invalid_utf8);
    expect_error(detector.detect("Hello", {.max_candidates = 0}),
                 TranslationErrorCode::invalid_argument);
    expect_error(detector.detect("Hello", {.min_confidence = 1.5f}),
                 TranslationErrorCode::invalid_argument);
    expect_error(detector.detect("Hello", {.allowed_languages = {"bad_tag"}}),
                 TranslationErrorCode::invalid_argument);

    const auto empty = detector.detect("");
    CHECK(empty && empty.value().language == "und" && !empty.value().is_reliable);

    const auto nums = detector.detect("12345 67890 !!! 🌍");
    CHECK(nums && nums.value().language == "und" && !nums.value().is_reliable);
}

void detect_allowed_languages_filter() {
    HeuristicLanguageDetector detector;
    const auto res = detector.detect(
        "Hello world, this is a test.",
        {.max_candidates = 2, .min_confidence = 0.5f, .allowed_languages = {"en-US", "pl"}});
    CHECK(res && res.value().language == "en-US" && res.value().is_reliable);
    CHECK(res.value().candidates.size() <= 2);
}

void auto_detect_pipeline_and_custom_detector() {
    auto engine = std::make_shared<MockEngine>();
    engine->state->on_translate = [](const auto& req, auto) -> Result<EngineTranslationResult> {
        return EngineTranslationResult{"[" + req.languages.source + "->" + req.languages.target +
                                       "] " + std::string(req.text)};
    };

    Translator translator(engine);

    // Auto-detect English -> Polish
    const auto r_en = translator.translate({"Hello world, this is a simple test.", {"auto", "pl"}});
    CHECK(r_en);
    CHECK(r_en.value().languages == (LanguagePair{"en", "pl"}));
    CHECK(r_en.value().text == "[en->pl] Hello world, this is a simple test.");

    // Auto-detect Polish -> Polish hits identity no-op without calling engine
    const int calls_before = engine->state->calls.load();
    const auto r_id =
        translator.translate({"Dzień dobry, dziękuję bardzo za pomoc!", {"AUTO", "pl"}});
    CHECK(r_id);
    CHECK(r_id.value().languages == (LanguagePair{"pl", "pl"}));
    CHECK(r_id.value().engine_id.empty());
    CHECK(engine->state->calls.load() == calls_before);

    // Undetermined input fails with unsupported_language
    expect_error(translator.translate({"12345 !!!", {"auto", "pl"}}),
                 TranslationErrorCode::unsupported_language);
    expect_error(translator.translate({"", {"auto", "pl"}}),
                 TranslationErrorCode::unsupported_language);

    // Custom injected detector
    class FixedDetector final : public ILanguageDetector {
       public:
        Result<LanguageDetectionResult> detect(std::string_view,
                                               const LanguageDetectionOptions&) const override {
            return LanguageDetectionResult{"pl", 0.99f, true, {{"pl", 0.99f}}};
        }
    };
    Translator custom_translator(engine, {}, {}, {}, {}, std::make_shared<FixedDetector>());
    const auto r_custom = custom_translator.translate({"xyz", {"auto", "en"}});
    CHECK(r_custom && r_custom.value().languages == (LanguagePair{"pl", "en"}));
}

void detect_allowed_regional_and_unknown() {
    HeuristicLanguageDetector detector;

    // Sibling regional tags (en-US, en-GB, en-AU) must NOT collapse confidence below min_confidence
    const auto reg = detector.detect("Hello world, please translate this sentence with care.",
                                     {.max_candidates = 3,
                                      .min_confidence = 0.5f,
                                      .allowed_languages = {"en-US", "en-GB", "en-AU", "pl"}});
    CHECK(reg && reg.value().is_reliable && reg.value().confidence >= 0.5f);

    // German text filtered to only {en, pl} must NOT inflate confidence to 1.0
    const auto disallowed = detector.detect(
        "Guten Morgen, das ist eine sehr gute Übersetzung für die Welt.",
        {.max_candidates = 2, .min_confidence = 0.5f, .allowed_languages = {"en", "pl"}});
    CHECK(disallowed && !disallowed.value().is_reliable);
}

void detect_mixed_han_and_kana() {
    HeuristicLanguageDetector detector;
    // Chinese sentence with one stray Japanese Hiragana character must not be 100% confident 'ja'
    const auto res =
        detector.detect("今天天气很好我们去公园玩吧这是一个非常长的中文句子用来测试の");
    CHECK(res);
    CHECK(res.value().language == "zh");
}

void detect_german_uppercase_sharp_s() {
    HeuristicLanguageDetector detector;
    const auto res = detector.detect("GROẞE STRAẞE");
    CHECK(res && res.value().language == "de" && res.value().is_reliable);
}

void detect_limits_exceptions_and_regional_order() {
    auto engine = std::make_shared<MockEngine>();

    Translator small_tr(engine, TranslatorConfig{.max_input_bytes = 8, .max_output_bytes = 64});
    expect_error(small_tr.detect_language("This text is definitely longer than 8 bytes."),
                 TranslationErrorCode::input_too_large);

    class ThrowingDetector final : public ILanguageDetector {
       public:
        Result<LanguageDetectionResult> detect(std::string_view,
                                               const LanguageDetectionOptions&) const override {
            throw std::runtime_error("detector boom");
        }
    };
    Translator throw_tr(engine, {}, {}, {}, {}, std::make_shared<ThrowingDetector>());
    expect_error(throw_tr.detect_language("Hello"), TranslationErrorCode::internal_error);

    HeuristicLanguageDetector detector;
    const auto us_first =
        detector.detect("Hello world, please translate this sentence.",
                        {.max_candidates = 2, .allowed_languages = {"en-US", "en-GB"}});
    CHECK(us_first && us_first.value().language == "en-US");
    const auto gb_first =
        detector.detect("Hello world, please translate this sentence.",
                        {.max_candidates = 2, .allowed_languages = {"en-GB", "en-US"}});
    CHECK(gb_first && gb_first.value().language == "en-GB");
}

}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"detect_scripts", detect_scripts},
        {"detect_latin_languages", detect_latin_languages},
        {"detect_validation_and_undetermined", detect_validation_and_undetermined},
        {"detect_allowed_languages_filter", detect_allowed_languages_filter},
        {"auto_detect_pipeline_and_custom_detector", auto_detect_pipeline_and_custom_detector},
        {"detect_allowed_regional_and_unknown", detect_allowed_regional_and_unknown},
        {"detect_mixed_han_and_kana", detect_mixed_han_and_kana},
        {"detect_german_uppercase_sharp_s", detect_german_uppercase_sharp_s},
        {"detect_limits_exceptions_and_regional_order",
         detect_limits_exceptions_and_regional_order},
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
