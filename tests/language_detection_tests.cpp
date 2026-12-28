#include <cmath>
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

    const auto hi = detector.detect("नमस्ते, आप कैसे हैं? यह हिंदी भाषा है।");
    CHECK(hi && hi.value().language == "hi" && hi.value().is_reliable);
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

    // Auto-detect with placeholder protection ignores English HTML/URL markup.
    TranslationOptions pp_opts;
    pp_opts.placeholder_protection = PlaceholderProtectionOptions{};
    const auto r_markup = translator.translate(
        {"Zapisz grę <div class=\"settings-world\">https://example.com/welcome/please</div>",
         {"auto", "en"},
         pp_opts});
    CHECK(r_markup && r_markup.value().languages == (LanguagePair{"pl", "en"}));
}

void detect_allowed_regional_and_unknown() {
    HeuristicLanguageDetector detector;

    // Sibling regional tags (en-US, en-GB, en-AU) split base probability evenly and report
    // is_reliable = false because the heuristic detector cannot disambiguate regional variants.
    const auto reg = detector.detect("Hello world, please translate this sentence with care.",
                                     {.max_candidates = 3,
                                      .min_confidence = 0.5f,
                                      .allowed_languages = {"en-US", "en-GB", "en-AU", "pl"}});
    CHECK(reg);
    CHECK(reg.value().language == "en-US");
    CHECK(!reg.value().is_reliable);
    CHECK(reg.value().confidence <= 0.34f);
    float sum = 0.0f;
    for (const auto& c : reg.value().candidates) {
        sum += c.confidence;
    }
    CHECK(sum <= 1.001f);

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
    CHECK(us_first && us_first.value().language == "en-US" && !us_first.value().is_reliable);
    const auto gb_first =
        detector.detect("Hello world, please translate this sentence.",
                        {.max_candidates = 2, .allowed_languages = {"en-GB", "en-US"}});
    CHECK(gb_first && gb_first.value().language == "en-GB" && !gb_first.value().is_reliable);
}

void detect_regional_ties_normalized_and_unreliable() {
    HeuristicLanguageDetector detector;

    // 2-way regional tie: confidence is split (<= 0.5 each, sum <= 1.0) and unreliable
    const auto tie2 = detector.detect(
        "Hello world, please translate this sentence with care.",
        {.max_candidates = 3, .min_confidence = 0.5f, .allowed_languages = {"en-US", "en-GB"}});
    CHECK(tie2);
    CHECK(tie2.value().language == "en-US");
    CHECK(!tie2.value().is_reliable);
    CHECK(tie2.value().candidates.size() == 2);
    CHECK(tie2.value().confidence <= 0.501f);
    CHECK(std::fabs(tie2.value().candidates[0].confidence - tie2.value().candidates[1].confidence) <
          1e-5f);
    CHECK(tie2.value().candidates[0].confidence + tie2.value().candidates[1].confidence <= 1.001f);

    // Even with a low min_confidence and max_candidates = 1, a regional tie stays unreliable
    const auto low_thresh = detector.detect(
        "Hello world, please translate this sentence with care.",
        {.max_candidates = 1, .min_confidence = 0.1f, .allowed_languages = {"en-US", "en-GB"}});
    CHECK(low_thresh);
    CHECK(low_thresh.value().candidates.size() == 1);
    CHECK(!low_thresh.value().is_reliable);
    CHECK(low_thresh.value().confidence <= 0.501f);

    // Duplicate identical tags in allowed_languages must deduplicate and NOT create a false tie
    const auto dedup = detector.detect("Hello world, please translate this sentence with care.",
                                       {.max_candidates = 2,
                                        .min_confidence = 0.5f,
                                        .allowed_languages = {"en-US", "en-us", "pl"}});
    CHECK(dedup && dedup.value().language == "en-US" && dedup.value().is_reliable &&
          dedup.value().confidence >= 0.5f);

    // Non-tied language in a whitelist with regional siblings elsewhere remains reliable
    const auto pl_ok = detector.detect("Dzień dobry, czy możesz przetłumaczyć ten tekst na polski?",
                                       {.max_candidates = 3,
                                        .min_confidence = 0.5f,
                                        .allowed_languages = {"en-US", "en-GB", "pl"}});
    CHECK(pl_ok && pl_ok.value().language == "pl" && pl_ok.value().is_reliable);
}

void detect_unsupported_shared_scripts_calibrated() {
    HeuristicLanguageDetector detector;

    // Supported shared-script languages remain reliable without claiming bogus 1.0 certainty
    for (const auto& [expected, sample] :
         std::vector<std::pair<std::string_view, std::string_view>>{
             {"ru", "Привет, как дела? Это русский язык."},
             {"ru", "Привет, мир!"},
             {"uk", "Привіт, як твої справи? Це українська мова."},
             {"ar", "مرحبا بالعالم"},
             {"ar", "هذا نص عربي جميل للترجمة إلى اللغة العربية."},
             {"hi", "नमस्ते, आप कैसे हैं? यह हिंदी भाषा है।"},
             {"hi", "यह एक अच्छा दिन है और मैं बाजार जा रहा हूँ।"},
         }) {
        const auto res = detector.detect(sample);
        CHECK(res);
        CHECK(res.value().language == expected);
        CHECK(res.value().is_reliable);
        CHECK(res.value().confidence >= 0.5f && res.value().confidence < 0.99f);
    }

    // Unsupported languages sharing Cyrillic, Arabic, or Devanagari must NOT get false 1.0
    // confidence or be marked reliable as ru/uk/ar/hi.
    const std::vector<std::string_view> unsupported_samples = {
        // Cyrillic: Serbian (with and without ј), Bulgarian, Belarusian (with and without ў),
        // Kazakh, neutral Cyrillic
        "Здраво, како сте? Ово је српски језик.",
        "Добар дан, како сте данас?",
        "Здравей, как си? Това е български език.",
        "Дзякуй, усё добра ў Беларусі.",
        "Прывітанне, як справы? Гэта беларуская мова.",
        "Сәлем, қалайсың? Бұл қазақ тілі.",
        "Космодром галактика планета.",
        // Arabic script: Persian (standard & Arabic-keyboard), Urdu, neutral Arabic script
        "سلام، حال شما چطور است؟ این یک متن فارسی است.",
        "من در خانه هستم و این برای شما خوب است",
        "السلام علیکم، آپ کیسے ہیں؟ یہ اردو زبان ہے۔",
        "قلم دفتر سفر",
        // Devanagari script: Marathi (with and without ळ), Nepali, Sanskrit, neutral Devanagari
        "सकाळी शाळेत जा.",
        "तुम्ही कसे आहात? मला मराठी भाषा आवडते आणि हे खूप छान आहे.",
        "नमस्ते, तपाईंलाई कस्तो छ? यो नेपाली भाषा हो।",
        "अहं संस्कृतं पठामि। सत्यमेव जयते।",
        "कमल जल फल",
    };

    for (std::string_view sample : unsupported_samples) {
        const auto res = detector.detect(sample);
        CHECK(res);
        CHECK(!res.value().is_reliable);
        CHECK(res.value().confidence < 0.5f);
    }
}

void detect_shared_script_ui_and_unsupported_latin() {
    HeuristicLanguageDetector detector;

    // realistic UI/domain phrases in ru, uk, ar, hi must remain reliable.
    for (const auto& [expected, sample] :
         std::vector<std::pair<std::string_view, std::string_view>>{
             {"ru", "Сохранить настройки графики"},
             {"ru", "Загрузка сохранений, пожалуйста подождите"},
             {"ru", "Обновление системы завершено успешно, перезагрузите устройство"},
             {"ru", "Подключение к серверу потеряно, проверьте интернет соединение"},
             {"uk", "Зберегти налаштування графіки та продовжити гру"},
             {"ar", "تحديث نظام تشغيل متوقف مؤقتا"},
             {"hi", "मुख्य मेनू नया खेल सेटिंग्स सहेजें बाहर निकलें"},
             {"hi", "आगे बढ़ें और ग्राफिक्स सेटिंग्स सहेजें ताकि प्रदर्शन बेहतर हो"},
             // Verify common Spanish/French/Portuguese sentences with "de"/"este" stay reliable
             {"es", "El libro de la casa de mi madre es de madera, pero este texto es bueno."},
             {"fr", "Le livre de la maison de mon ami est dans cette ville pour nous."},
             {"pt", "O livro de casa está muito bom para você fazer este trabalho."},
         }) {
        const auto res = detector.detect(sample);
        CHECK(res);
        CHECK(res.value().language == expected);
        CHECK(res.value().is_reliable);
    }

    // Unsupported Latin-script languages must not be reliably misclassified as de/pl/en/es.
    for (std::string_view sample : {
             "God morgon, hur mår du? Det här är en bra översättning.",
             "Merhaba dünya, nasılsınız? Bu bir testtir.",
             "Dobrý den, jak se máte? Děkuji za překlad.",
             "Köszönöm szépen, jó reggelt kívánok!",
             "Goedemorgen, bedankt voor uw hulp met deze vertaling.",
         }) {
        const auto res = detector.detect(sample);
        CHECK(res);
        CHECK(!res.value().is_reliable);
        CHECK(res.value().confidence < 0.5f);
    }
}

void detect_cyrillic_word_order_invariance_and_nfd() {
    HeuristicLanguageDetector detector;

    // Cyrillic detection must be invariant to word order (whether a
    // Bulgarian hard-sign word appears at the start or end of the sentence).
    const auto bg_first = detector.detect("български текст с думи за превод на съдържание");
    const auto bg_last = detector.detect("текст с думи за превод на съдържание български");
    CHECK(bg_first && bg_last);
    CHECK(!bg_first.value().is_reliable && !bg_last.value().is_reliable);
    CHECK(bg_first.value().language == bg_last.value().language);
    CHECK(std::fabs(bg_first.value().confidence - bg_last.value().confidence) < 1e-5f);

    // NFD (decomposed combining marks from macOS/iOS) must match NFC
    // for Polish, German, French, and unsupported Latin (Czech/Swedish).
    const auto pl_nfc = detector.detect("Dzień dobry, czy możesz przetłumaczyć ten tekst?");
    const auto pl_nfd =
        detector.detect("Dzien\u0301 dobry, czy moz\u0307esz przet\u0142umaczyc\u0301 ten tekst?");
    CHECK(pl_nfc && pl_nfd);
    CHECK(pl_nfd.value().language == "pl" && pl_nfd.value().is_reliable);
    CHECK(std::fabs(pl_nfc.value().confidence - pl_nfd.value().confidence) < 1e-4f);

    const auto de_nfd =
        detector.detect("Guten Morgen, das ist eine sehr gute U\u0308bersetzung fu\u0308r dich.");
    CHECK(de_nfd && de_nfd.value().language == "de" && de_nfd.value().is_reliable);

    // NFD Czech ("De\u030Ckuji za pr\u030Ceklad") must still be recognized as unsupported Latin
    const auto cs_nfd =
        detector.detect("Dobry\u0301 den, jak se ma\u0301te? De\u030Ckuji za pr\u030Ceklad.");
    CHECK(cs_nfd && !cs_nfd.value().is_reliable && cs_nfd.value().confidence < 0.5f);

    // multi-combining NFD sequences (Vietnamese e+0302+0301 = ế,
    // o+0302+0300 = ồ, a+0302+0301 = ấ) must not drop the second mark and falsely score as fr/pt.
    // Both canonical NFD (U+0323 before U+0302/U+0306) and non-canonical order must work.
    const auto vi_nfd_canon = detector.detect(
        "Tie\u0302\u0301ng Vie\u0323\u0302t ra\u0302\u0301t de\u0302\u0303 "
        "do\u0302\u0300ng bo\u0323\u0302.");
    CHECK(vi_nfd_canon && !vi_nfd_canon.value().is_reliable &&
          vi_nfd_canon.value().confidence < 0.5f);
    const auto vi_nfd_noncanon = detector.detect(
        "Tie\u0302\u0301ng Vie\u0302\u0323t ra\u0302\u0301t de\u0302\u0303 "
        "do\u0302\u0300ng bo\u0302\u0323.");
    CHECK(vi_nfd_noncanon && !vi_nfd_noncanon.value().is_reliable &&
          vi_nfd_noncanon.value().confidence < 0.5f);

    // unsupported scripts (Georgian, Armenian, Bengali) mixed with an English word
    // must NOT falsely classify as English with 1.0 confidence; pure Georgian returns "und".
    const auto ka_pure = detector.detect("გამარჯობა, როგორ ხარ?");
    CHECK(ka_pure && ka_pure.value().language == "und" && !ka_pure.value().is_reliable);

    const auto ka_en = detector.detect("გამარჯობა, როგორ ხარ? Hello");
    CHECK(ka_en && !ka_en.value().is_reliable && ka_en.value().confidence < 0.5f);

    const auto bn_en = detector.detect("আপনি কেমন আছেন? Hello");
    CHECK(bn_en && !bn_en.value().is_reliable && bn_en.value().confidence < 0.5f);

    // Halfwidth Katakana should still detect Japanese reliably.
    const auto hw_ja = detector.detect("ｺﾝﾆﾁﾊ ｾｶｲ");
    CHECK(hw_ja && hw_ja.value().language == "ja" && hw_ja.value().is_reliable);

    // Short German/Portuguese phrases with "Dank"/"nem" must remain reliable.
    const auto de_dank = detector.detect("Vielen Dank!");
    CHECK(de_dank && de_dank.value().language == "de" && de_dank.value().is_reliable);

    const auto pt_nem = detector.detect("Não posso fazer isso, nem você pode.");
    CHECK(pt_nem && pt_nem.value().language == "pt" && pt_nem.value().is_reliable);

    // Single isolated non-Latin symbol/character must not report is_reliable = true.
    for (std::string_view single_char : {"α = 10", "א", "人"}) {
        const auto sc = detector.detect(single_char);
        CHECK(sc && !sc.value().is_reliable && sc.value().confidence < 0.5f);
    }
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
        {"detect_regional_ties_normalized_and_unreliable",
         detect_regional_ties_normalized_and_unreliable},
        {"detect_unsupported_shared_scripts_calibrated",
         detect_unsupported_shared_scripts_calibrated},
        {"detect_shared_script_ui_and_unsupported_latin",
         detect_shared_script_ui_and_unsupported_latin},
        {"detect_cyrillic_word_order_invariance_and_nfd",
         detect_cyrillic_word_order_invariance_and_nfd},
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
