#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "breezly/translator.hpp"
#include "support/mock_engine.hpp"

using namespace breezly;
using breezly::test::MockEngine;
using namespace std::chrono_literals;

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

void replace_first(std::string& text, std::string_view from, std::string_view to) {
    const std::size_t pos = text.find(from);
    if (pos != std::string::npos) {
        text.replace(pos, from.size(), to);
    }
}

void pipeline_placeholder_protection() {
    auto engine = std::make_shared<MockEngine>();
    std::string seen_by_engine;
    engine->state->on_translate = [&](const auto& req, auto) -> Result<EngineTranslationResult> {
        seen_by_engine = std::string(req.text);
        std::string out = seen_by_engine;
        replace_first(out, "Hello ", "Cześć ");
        replace_first(out, " visit ", " odwiedź ");
        return EngineTranslationResult{std::move(out)};
    };

    Translator translator(engine);
    TranslationOptions opts;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    const auto res = translator.translate(
        {"Hello {player_name} at NPC_001, visit https://example.com <br/> `run()`",
         {"en", "pl"},
         opts});
    CHECK(res);
    CHECK(seen_by_engine.find("{player_name}") == std::string::npos);
    CHECK(seen_by_engine.find("NPC_001") == std::string::npos);
    CHECK(seen_by_engine.find("https://example.com") == std::string::npos);
    CHECK(seen_by_engine.find("<br/>") == std::string::npos);
    CHECK(seen_by_engine.find("`run()`") == std::string::npos);
    CHECK(res.value().text ==
          "Cześć {player_name} at NPC_001, odwiedź https://example.com <br/> `run()`");

    // Engine drops placeholder -> placeholder_corrupted with engine_id
    engine->state->on_translate = [](const auto&, auto) -> Result<EngineTranslationResult> {
        return EngineTranslationResult{"Cześć bez tokenu"};
    };
    const auto corrupted = translator.translate({"Hello {player_name}", {"en", "pl"}, opts});
    expect_error(corrupted, TranslationErrorCode::placeholder_corrupted);
    CHECK(corrupted.error().engine_id == "mock");
}

void pipeline_glossary() {
    auto engine = std::make_shared<MockEngine>();
    std::string seen_by_engine;
    engine->state->on_translate = [&](const auto& req, auto) -> Result<EngineTranslationResult> {
        seen_by_engine = std::string(req.text);
        std::string out = seen_by_engine;
        replace_first(out, "Drink ", "Wypij ");
        return EngineTranslationResult{std::move(out)};
    };

    auto glossary = std::make_shared<Glossary>(LanguagePair{"EN", "PL"});
    CHECK(glossary->add_rule("Mana Potion", "Mikstura Many"));

    Translator translator(engine);
    const auto res = translator.translate(
        {"Drink Mana Potion.", {"en", "pl"}, TranslationOptions{.glossary = glossary}});
    CHECK(res);
    CHECK(seen_by_engine.find("Mana Potion") == std::string::npos);
    CHECK(res.value().text == "Wypij Mikstura Many.");

    // Mismatched glossary pair must fail before loading model
    auto wrong_glossary = std::make_shared<Glossary>(LanguagePair{"de", "pl"});
    CHECK(wrong_glossary->add_rule("Trank", "Mikstura"));
    const int loads_before = engine->state->loads.load();
    expect_error(
        translator.translate(
            {"Drink Trank.", {"en", "pl"}, TranslationOptions{.glossary = wrong_glossary}}),
        TranslationErrorCode::invalid_argument);
    CHECK(engine->state->loads.load() == loads_before);

    // Pair-agnostic glossary works on any pair
    auto global_glossary = std::make_shared<Glossary>();
    CHECK(global_glossary->add_rule("HP", "PŻ"));
    const auto agnostic = translator.translate(
        {"Drink HP", {"en", "pl"}, TranslationOptions{.glossary = global_glossary}});
    CHECK(agnostic && agnostic.value().text == "Wypij PŻ");
}

void pipeline_combined_no_token_collision() {
    auto engine = std::make_shared<MockEngine>();
    std::string seen_by_engine;
    engine->state->on_translate = [&](const auto& req, auto) -> Result<EngineTranslationResult> {
        seen_by_engine = std::string(req.text);
        std::string out = seen_by_engine;
        replace_first(out, "gives ", "daje ");
        return EngineTranslationResult{std::move(out)};
    };

    // Adversarial glossary rules whose source terms appear inside __BREEZLY_PH_0__
    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(glossary->add_rule("BREEZLY", "BreezlyPL"));
    CHECK(glossary->add_rule("PH", "CORRUPTED_PH", false));
    CHECK(glossary->add_rule("Fire Sword", "Ognisty Miecz"));

    TranslationOptions opts;
    opts.glossary = glossary;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    Translator translator(engine);
    const auto res = translator.translate(
        {"BREEZLY gives Fire Sword to {player_name} (NPC_001).", {"en", "pl"}, opts});
    CHECK(res);
    CHECK(seen_by_engine.find("{player_name}") == std::string::npos);
    CHECK(seen_by_engine.find("Fire Sword") == std::string::npos);
    CHECK(res.value().text == "BreezlyPL daje Ognisty Miecz to {player_name} (NPC_001).");
}

void stream_with_options() {
    auto engine = std::make_shared<MockEngine>();
    engine->state->on_translate = [](const auto& req, auto) -> Result<EngineTranslationResult> {
        std::string out(req.text);
        replace_first(out, "Take ", "Weź ");
        replace_first(out, "Meet ", "Spotkaj ");
        return EngineTranslationResult{std::move(out)};
    };

    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(glossary->add_rule("Iron Key", "Żelazny Klucz"));

    Translator translator(engine);
    StreamOptions stream_opts;
    stream_opts.translation_options.glossary = glossary;
    stream_opts.translation_options.placeholder_protection = PlaceholderProtectionOptions{};

    // Eager validation on mismatched glossary
    auto bad_glossary = std::make_shared<Glossary>(LanguagePair{"fr", "pl"});
    expect_error(
        translator.create_stream({"en", "pl"}, {.translation_options = {.glossary = bad_glossary}}),
        TranslationErrorCode::invalid_argument);

    auto stream_res = translator.create_stream({"en", "pl"}, stream_opts);
    CHECK(stream_res);
    auto stream = std::move(stream_res).value();

    auto r1 = stream.push("Take Iron Key, {player_name}. ");
    CHECK(r1 && r1.value().size() == 1);
    CHECK(r1.value()[0].text == "Weź Żelazny Klucz, {player_name}.");

    auto r2 = stream.push("Meet NPC_007");
    CHECK(r2 && r2.value().empty());

    auto fin = stream.finish();
    CHECK(fin && fin.value().size() == 1);
    CHECK(fin.value()[0].text == "Spotkaj NPC_007");
}

void session_lifecycle_and_reload() {
    auto engine = std::make_shared<MockEngine>();
    auto glossary = std::make_shared<Glossary>(LanguagePair{"EN", "PL"});
    CHECK(glossary->add_rule("Quest", "Zadanie"));

    Translator translator(engine);

    // Invalid language or mismatched glossary fails at create_session()
    expect_error(translator.create_session({"en_US", "pl"}),
                 TranslationErrorCode::invalid_argument);
    auto wrong_glossary = std::make_shared<Glossary>(LanguagePair{"pl", "en"});
    expect_error(translator.create_session({"en", "pl"}, {.glossary = wrong_glossary}),
                 TranslationErrorCode::invalid_argument);

    TranslationOptions opts;
    opts.glossary = glossary;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    auto session_res = translator.create_session({"EN", "PL"}, opts);
    CHECK(session_res);
    auto session = std::move(session_res).value();
    CHECK(session.languages() == (LanguagePair{"en", "pl"}));
    // Session is a logical context: no model loaded until translate() is invoked.
    CHECK(engine->state->loads == 0);

    auto r1 = session.translate("Quest for {hero}");
    CHECK(r1 && r1.value().text == "Zadanie for {hero}");
    CHECK(engine->state->loads == 1);
    CHECK(engine->state->destroyed == 0);

    // Switch resident model via translator on another language pair -> evicts en-pl model
    CHECK(translator.translate({"Cześć", {"pl", "en"}}));
    CHECK(engine->state->loads == 2);
    CHECK(engine->state->destroyed == 1);

    // Session transparently reloads en-pl model and keeps working
    auto r2 = session.translate("Quest NPC_002");
    CHECK(r2 && r2.value().text == "Zadanie NPC_002");
    CHECK(engine->state->loads == 3);
    CHECK(engine->state->destroyed == 2);

    // Session stream inherits glossary and placeholder options
    auto stream_res = session.create_stream({.max_buffer_bytes = 128});
    CHECK(stream_res);
    auto stream = std::move(stream_res).value();
    auto s1 = stream.push("Quest for {hero}. ");
    CHECK(s1 && s1.value().size() == 1);
    CHECK(s1.value()[0].text == "Zadanie for {hero}.");
    CHECK(stream.finish());
}

void session_concurrency() {
    auto engine = std::make_shared<MockEngine>();
    engine->state->on_translate = [](const auto& req, auto) -> Result<EngineTranslationResult> {
        std::this_thread::sleep_for(2ms);
        return EngineTranslationResult{std::string(req.text)};
    };

    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(glossary->add_rule("Gold", "Złoto"));

    Translator translator(engine);
    auto session = translator
                       .create_session({"en", "pl"},
                                       {.glossary = glossary,
                                        .placeholder_protection = PlaceholderProtectionOptions{}})
                       .value();

    std::vector<std::future<Result<TranslationResult>>> tasks;
    for (int i = 0; i < 12; ++i) {
        tasks.push_back(std::async(std::launch::async,
                                   [&] { return session.translate("Found Gold for {player}"); }));
    }
    for (auto& task : tasks) {
        const auto res = task.get();
        CHECK(res && res.value().text == "Found Złoto for {player}");
    }
    CHECK(engine->state->loads == 1);
    CHECK(engine->state->calls == 12);
    CHECK(engine->state->peak == 1);
}

void session_cache_inheritance_and_limits() {
    auto engine = std::make_shared<MockEngine>();
    auto cache = std::make_shared<TranslationCache>();
    Translator translator(engine, TranslatorConfig{.max_input_bytes = 24, .max_output_bytes = 256},
                          {}, cache);

    // Session with use_cache = false propagates to created streams
    TranslationOptions no_cache_opts;
    no_cache_opts.use_cache = false;
    auto session = translator.create_session({"en", "pl"}, no_cache_opts).value();
    auto stream = session.create_stream().value();
    CHECK(stream.push("Hello. "));
    CHECK(stream.push("Hello. "));
    CHECK(stream.finish());
    CHECK(cache->stats().entries == 0);
    CHECK(engine->state->calls == 2);

    // Raw input fits 24 bytes ("{a} {b}"), but placeholder expansion exceeds config.max_input_bytes
    TranslationOptions pp_opts;
    pp_opts.placeholder_protection = PlaceholderProtectionOptions{};
    expect_error(translator.translate({"{a} {b}", {"en", "pl"}, pp_opts}),
                 TranslationErrorCode::input_too_large);

    // Auto-detected Polish text with en->pl glossary hits identity no-op cleanly
    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(glossary->add_rule("Sword", "Miecz"));
    const auto id_res = translator.translate(
        {"Dzień dobry!", {"auto", "pl"}, TranslationOptions{.glossary = glossary}});
    CHECK(id_res && id_res.value().text == "Dzień dobry!");
    CHECK(id_res.value().languages == (LanguagePair{"pl", "pl"}));
}

void cross_stage_placeholder_glossary_collision() {
    auto engine = std::make_shared<MockEngine>();
    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    // Target term literally contains "__BREEZLY_PH_0__" -> must not collide with
    // PlaceholderProtector
    CHECK(glossary->add_rule("TOKEN", "__BREEZLY_PH_0__"));

    TranslationOptions opts;
    opts.glossary = glossary;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    Translator translator(engine);
    const auto res = translator.translate({"Hello {user} with TOKEN", {"en", "pl"}, opts});
    CHECK(res);
    CHECK(res.value().text == "Hello {user} with __BREEZLY_PH_0__");
}

void whole_word_glossary_adjacent_to_placeholders() {
    auto engine = std::make_shared<MockEngine>();
    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(glossary->add_rule("Mana", "ManaPL", true, true));
    CHECK(glossary->add_rule("HP", "PŻ", true, true));

    TranslationOptions opts;
    opts.glossary = glossary;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    Translator translator(engine);

    const auto r1 = translator.translate({"<b>Mana</b> and <span>HP</span>", {"en", "pl"}, opts});
    CHECK(r1 && r1.value().text == "<b>ManaPL</b> and <span>PŻ</span>");

    const auto r2 = translator.translate({"{count}HP and {hero}Mana", {"en", "pl"}, opts});
    CHECK(r2 && r2.value().text == "{count}PŻ and {hero}ManaPL");

    // Partial words adjacent to HTML/placeholders must still NOT be matched
    const auto r3 =
        translator.translate({"<b>Manager</b> and <span>PHP</span> {x}HPx", {"en", "pl"}, opts});
    CHECK(r3 && r3.value().text == "<b>Manager</b> and <span>PHP</span> {x}HPx");

    // Prefix skip_tokens passed directly must match longest token first (order-independent)
    const std::vector<std::string> prefix_skips = {"__T", "__T_1__"};
    auto m_pref = glossary->apply_before_translation("__T_1__HP", prefix_skips);
    CHECK(m_pref);
    auto r_pref =
        glossary->restore_after_translation(m_pref.value().text, m_pref.value().replacements);
    CHECK(r_pref && r_pref.value() == "__T_1__PŻ");
}

void audit_regressions_pipeline_aliases_and_moved_from() {
    auto engine = std::make_shared<MockEngine>();

    {
        Translator tr(engine);
        auto gl = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
        CHECK(gl->add_rule("Player_", "Gracz", true, false));
        TranslationOptions opts;
        opts.glossary = gl;
        opts.placeholder_protection = PlaceholderProtectionOptions{};
        auto r = tr.translate({"Player{hero}", {"en", "pl"}, opts});
        CHECK(r && r.value().text == "Player{hero}");
    }

    {
        auto reg = std::make_shared<LanguageRegistry>();
        CHECK(reg->register_alias("pol", "pl"));
        CHECK(reg->register_pair({"en", "pol"}));
        CHECK(reg->register_pair({"pol", "en"}));

        class AliasDetector final : public ILanguageDetector {
           public:
            Result<LanguageDetectionResult> detect(std::string_view,
                                                   const LanguageDetectionOptions&) const override {
                return LanguageDetectionResult{"pol", 0.99f, true, {{"pol", 0.99f}}};
            }
        };

        Translator tr(engine, {}, {}, {}, reg, std::make_shared<AliasDetector>());
        auto gl = std::make_shared<Glossary>(LanguagePair{"en", "pol"});
        CHECK(gl->add_rule("HP", "PŻ"));
        TranslationOptions opts;
        opts.glossary = gl;
        auto r1 = tr.translate({"50 HP", {"en", "pl"}, opts});
        CHECK(r1 && r1.value().text == "50 PŻ");

        auto sess = tr.create_session({"en", "pl"}, opts);
        CHECK(sess);
        auto sr = sess.value().translate("10 HP");
        CHECK(sr && sr.value().text == "10 PŻ");

        auto r_auto = tr.translate({"Cześć", {"auto", "en"}});
        CHECK(r_auto && r_auto.value().languages == (LanguagePair{"pl", "en"}));
    }

    {
        Translator tr(engine);
        TranslationOptions bad_opts;
        PlaceholderProtectionOptions pp;
        pp.custom_literals = {""};
        bad_opts.placeholder_protection = pp;
        expect_error(tr.translate({"Hello world, this is English text.", {"auto", "en"}, bad_opts}),
                     TranslationErrorCode::invalid_argument);
    }

    {
        Translator tr1(engine);
        Translator tr2 = std::move(tr1);
        expect_error(tr1.translate({"Hi", {"en", "pl"}}), TranslationErrorCode::invalid_argument);
        expect_error(tr1.create_session({"en", "pl"}), TranslationErrorCode::invalid_argument);
        expect_error(tr1.create_stream({"en", "pl"}), TranslationErrorCode::invalid_argument);

        auto s1 = tr2.create_session({"en", "pl"}).value();
        auto s2 = std::move(s1);
        expect_error(s1.translate("Hi"), TranslationErrorCode::invalid_argument);
        expect_error(s1.create_stream(), TranslationErrorCode::invalid_argument);
        CHECK(s2.translate("Hi"));

        auto st1 = tr2.create_stream({"en", "pl"}).value();
        auto st2 = std::move(st1);
        CHECK(st1.state() == StreamState::failed);
        expect_error(st1.push("Hi. "), TranslationErrorCode::invalid_stream_state);
        expect_error(st1.finish(), TranslationErrorCode::invalid_stream_state);
        CHECK(st2.push("Hi. "));
        CHECK(st2.finish());
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"pipeline_placeholder_protection", pipeline_placeholder_protection},
        {"pipeline_glossary", pipeline_glossary},
        {"pipeline_combined_no_token_collision", pipeline_combined_no_token_collision},
        {"stream_with_options", stream_with_options},
        {"session_lifecycle_and_reload", session_lifecycle_and_reload},
        {"session_concurrency", session_concurrency},
        {"session_cache_inheritance_and_limits", session_cache_inheritance_and_limits},
        {"cross_stage_placeholder_glossary_collision", cross_stage_placeholder_glossary_collision},
        {"whole_word_glossary_adjacent_to_placeholders",
         whole_word_glossary_adjacent_to_placeholders},
        {"audit_regressions_pipeline_aliases_and_moved_from",
         audit_regressions_pipeline_aliases_and_moved_from},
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
