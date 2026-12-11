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

#include "breezly_translate/translator.hpp"
#include "support/mock_backend.hpp"

using namespace breezly_translate;
using breezly_translate::test::MockBackend;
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
    auto backend = std::make_shared<MockBackend>();
    std::string seen_by_backend;
    backend->state->on_translate = [&](const auto& req, auto) -> Result<BackendTranslationResult> {
        seen_by_backend = std::string(req.text);
        std::string out = seen_by_backend;
        replace_first(out, "Hello ", "Cześć ");
        replace_first(out, " visit ", " odwiedź ");
        return BackendTranslationResult{std::move(out)};
    };

    Translator translator(backend);
    TranslationOptions opts;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    const auto res = translator.translate(
        {"Hello {player_name} at NPC_001, visit https://example.com <br/> `run()`",
         {"en", "pl"},
         opts});
    CHECK(res);
    CHECK(seen_by_backend.find("{player_name}") == std::string::npos);
    CHECK(seen_by_backend.find("NPC_001") == std::string::npos);
    CHECK(seen_by_backend.find("https://example.com") == std::string::npos);
    CHECK(seen_by_backend.find("<br/>") == std::string::npos);
    CHECK(seen_by_backend.find("`run()`") == std::string::npos);
    CHECK(res.value().text ==
          "Cześć {player_name} at NPC_001, odwiedź https://example.com <br/> `run()`");

    // Backend drops placeholder -> placeholder_corrupted with backend_id
    backend->state->on_translate = [](const auto&, auto) -> Result<BackendTranslationResult> {
        return BackendTranslationResult{"Cześć bez tokenu"};
    };
    const auto corrupted = translator.translate({"Hello {player_name}", {"en", "pl"}, opts});
    expect_error(corrupted, TranslationErrorCode::placeholder_corrupted);
    CHECK(corrupted.error().backend_id == "mock");
}

void pipeline_glossary() {
    auto backend = std::make_shared<MockBackend>();
    std::string seen_by_backend;
    backend->state->on_translate = [&](const auto& req, auto) -> Result<BackendTranslationResult> {
        seen_by_backend = std::string(req.text);
        std::string out = seen_by_backend;
        replace_first(out, "Drink ", "Wypij ");
        return BackendTranslationResult{std::move(out)};
    };

    auto glossary = std::make_shared<Glossary>(LanguagePair{"EN", "PL"});
    CHECK(glossary->add_rule("Mana Potion", "Mikstura Many"));

    Translator translator(backend);
    const auto res = translator.translate(
        {"Drink Mana Potion.", {"en", "pl"}, TranslationOptions{.glossary = glossary}});
    CHECK(res);
    CHECK(seen_by_backend.find("Mana Potion") == std::string::npos);
    CHECK(res.value().text == "Wypij Mikstura Many.");

    // Mismatched glossary pair must fail before loading model
    auto wrong_glossary = std::make_shared<Glossary>(LanguagePair{"de", "pl"});
    CHECK(wrong_glossary->add_rule("Trank", "Mikstura"));
    const int loads_before = backend->state->loads.load();
    expect_error(
        translator.translate(
            {"Drink Trank.", {"en", "pl"}, TranslationOptions{.glossary = wrong_glossary}}),
        TranslationErrorCode::invalid_argument);
    CHECK(backend->state->loads.load() == loads_before);

    // Pair-agnostic glossary works on any pair
    auto global_glossary = std::make_shared<Glossary>();
    CHECK(global_glossary->add_rule("HP", "PŻ"));
    const auto agnostic = translator.translate(
        {"Drink HP", {"en", "pl"}, TranslationOptions{.glossary = global_glossary}});
    CHECK(agnostic && agnostic.value().text == "Wypij PŻ");
}

void pipeline_combined_no_token_collision() {
    auto backend = std::make_shared<MockBackend>();
    std::string seen_by_backend;
    backend->state->on_translate = [&](const auto& req, auto) -> Result<BackendTranslationResult> {
        seen_by_backend = std::string(req.text);
        std::string out = seen_by_backend;
        replace_first(out, "gives ", "daje ");
        return BackendTranslationResult{std::move(out)};
    };

    // Adversarial glossary rules whose source terms appear inside __BREEZLY_PH_0__
    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(glossary->add_rule("BREEZLY", "BreezlyPL"));
    CHECK(glossary->add_rule("PH", "CORRUPTED_PH", false));
    CHECK(glossary->add_rule("Fire Sword", "Ognisty Miecz"));

    TranslationOptions opts;
    opts.glossary = glossary;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    Translator translator(backend);
    const auto res = translator.translate(
        {"BREEZLY gives Fire Sword to {player_name} (NPC_001).", {"en", "pl"}, opts});
    CHECK(res);
    CHECK(seen_by_backend.find("{player_name}") == std::string::npos);
    CHECK(seen_by_backend.find("Fire Sword") == std::string::npos);
    CHECK(res.value().text == "BreezlyPL daje Ognisty Miecz to {player_name} (NPC_001).");
}

void stream_with_options() {
    auto backend = std::make_shared<MockBackend>();
    backend->state->on_translate = [](const auto& req, auto) -> Result<BackendTranslationResult> {
        std::string out(req.text);
        replace_first(out, "Take ", "Weź ");
        replace_first(out, "Meet ", "Spotkaj ");
        return BackendTranslationResult{std::move(out)};
    };

    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(glossary->add_rule("Iron Key", "Żelazny Klucz"));

    Translator translator(backend);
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
    auto backend = std::make_shared<MockBackend>();
    auto glossary = std::make_shared<Glossary>(LanguagePair{"EN", "PL"});
    CHECK(glossary->add_rule("Quest", "Zadanie"));

    Translator translator(backend);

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
    CHECK(backend->state->loads == 0);

    auto r1 = session.translate("Quest for {hero}");
    CHECK(r1 && r1.value().text == "Zadanie for {hero}");
    CHECK(backend->state->loads == 1);
    CHECK(backend->state->destroyed == 0);

    // Switch resident model via translator on another language pair -> evicts en-pl model
    CHECK(translator.translate({"Cześć", {"pl", "en"}}));
    CHECK(backend->state->loads == 2);
    CHECK(backend->state->destroyed == 1);

    // Session transparently reloads en-pl model and keeps working
    auto r2 = session.translate("Quest NPC_002");
    CHECK(r2 && r2.value().text == "Zadanie NPC_002");
    CHECK(backend->state->loads == 3);
    CHECK(backend->state->destroyed == 2);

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
    auto backend = std::make_shared<MockBackend>();
    backend->state->on_translate = [](const auto& req, auto) -> Result<BackendTranslationResult> {
        std::this_thread::sleep_for(2ms);
        return BackendTranslationResult{std::string(req.text)};
    };

    auto glossary = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(glossary->add_rule("Gold", "Złoto"));

    Translator translator(backend);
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
    CHECK(backend->state->loads == 1);
    CHECK(backend->state->calls == 12);
    CHECK(backend->state->peak == 1);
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
