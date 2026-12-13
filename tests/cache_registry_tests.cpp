#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "breezly_translate/translator.hpp"
#include "support/mock_backend.hpp"

using namespace breezly_translate;
using breezly_translate::test::MockBackend;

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

void cache_hit_miss_and_bypass() {
    auto backend = std::make_shared<MockBackend>();
    backend->state->on_translate = [](const auto& req, auto) -> Result<BackendTranslationResult> {
        return BackendTranslationResult{"PL:" + std::string(req.text)};
    };
    auto cache = std::make_shared<TranslationCache>();
    Translator translator(backend, {}, {}, cache);

    const auto r1 = translator.translate({"Hello", {"en", "pl"}});
    CHECK(r1 && r1.value().text == "PL:Hello" && !r1.value().from_cache);
    CHECK(backend->state->calls == 1);

    const auto r2 = translator.translate({"Hello", {"EN", "PL"}});
    CHECK(r2 && r2.value().text == "PL:Hello" && r2.value().from_cache);
    CHECK(backend->state->calls == 1);

    // Explicit cache bypass on request
    const auto r3 =
        translator.translate({"Hello", {"en", "pl"}, TranslationOptions{.use_cache = false}});
    CHECK(r3 && r3.value().text == "PL:Hello" && !r3.value().from_cache);
    CHECK(backend->state->calls == 2);

    const auto stats = cache->stats();
    CHECK(stats.hits == 1);
    CHECK(stats.misses == 1);
    CHECK(stats.entries == 1);
}

void cache_eviction_lru_and_byte_bounds() {
    TranslationCache cache({.max_entries = 2, .max_bytes = 1024});
    const LanguagePair pair{"en", "pl"};

    cache.put({pair, "mock", "m", "1", "one"}, "jeden");
    cache.put({pair, "mock", "m", "1", "two"}, "dwa");
    // Touch "one" so "two" becomes least-recently-used
    CHECK(cache.get({pair, "mock", "m", "1", "one"}) == "jeden");

    cache.put({pair, "mock", "m", "1", "three"}, "trzy");
    CHECK(cache.get({pair, "mock", "m", "1", "two"}) == std::nullopt);
    CHECK(cache.get({pair, "mock", "m", "1", "one"}) == "jeden");
    CHECK(cache.get({pair, "mock", "m", "1", "three"}) == "trzy");
    CHECK(cache.stats().evictions == 1);

    // Oversized entry exceeding max_bytes is ignored without corrupting existing entries
    cache.put({pair, "mock", "m", "1", std::string(2048, 'x')}, "huge");
    CHECK(cache.stats().entries == 2);

    cache.clear();
    CHECK(cache.stats().entries == 0);
    CHECK(cache.stats().bytes == 0);
}

void cache_with_placeholders_and_stream() {
    auto backend = std::make_shared<MockBackend>();
    backend->state->on_translate = [](const auto& req, auto) -> Result<BackendTranslationResult> {
        return BackendTranslationResult{"Witaj " + std::string(req.text)};
    };
    auto cache = std::make_shared<TranslationCache>();
    Translator translator(backend, {}, {}, cache);

    TranslationOptions opts;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    // Different player names produce the same prepared_text ("__BREEZLY_PH_0__") -> cache hit!
    const auto r1 = translator.translate({"{alice}", {"en", "pl"}, opts});
    const auto r2 = translator.translate({"{bob}", {"en", "pl"}, opts});
    CHECK(r1 && r1.value().text == "Witaj {alice}" && !r1.value().from_cache);
    CHECK(r2 && r2.value().text == "Witaj {bob}" && r2.value().from_cache);
    CHECK(backend->state->calls == 1);

    // Stream shares the same cache across repeated sentences
    auto stream = translator.create_stream({"en", "pl"}, {.translation_options = opts}).value();
    auto s1 = stream.push("{charlie}. ");
    CHECK(s1 && s1.value().size() == 1);
    CHECK(s1.value()[0].text == "Witaj {charlie}.");
    CHECK(backend->state->calls == 2);

    auto s2 = stream.push("{dana}. ");
    CHECK(s2 && s2.value().size() == 1);
    CHECK(s2.value()[0].text == "Witaj {dana}.");
    CHECK(s2.value()[0].from_cache);
    CHECK(backend->state->calls == 2);
    CHECK(stream.finish());
}

void cache_concurrency() {
    auto backend = std::make_shared<MockBackend>();
    auto cache = std::make_shared<TranslationCache>(
        TranslationCacheConfig{.max_entries = 8, .max_bytes = 4096});
    Translator translator(backend, {}, {}, cache);

    std::vector<std::future<Result<TranslationResult>>> tasks;
    for (int i = 0; i < 24; ++i) {
        const std::string text = "msg_" + std::to_string(i % 4);
        tasks.push_back(std::async(
            std::launch::async, [&, text] { return translator.translate({text, {"en", "pl"}}); }));
    }
    for (auto& task : tasks) {
        CHECK(task.get());
    }
    CHECK(cache->stats().entries <= 4);
    CHECK(cache->stats().hits + cache->stats().misses == 24);
}

void language_registry_and_aliases() {
    auto backend = std::make_shared<MockBackend>();
    auto reg_res =
        LanguageRegistry::from_backend(*backend, {{"en", "pl"}, {"pl", "en"}, {"en", "ja"}});
    CHECK(reg_res);
    auto registry = std::make_shared<LanguageRegistry>(std::move(reg_res).value());
    CHECK(registry->pairs().size() == 2);
    CHECK(registry->register_language("en", "English"));
    CHECK(registry->register_alias("english", "en"));
    CHECK(registry->register_alias("polish", "PL"));
    CHECK(registry->display_name("english") == "English");
    CHECK(registry->has_language("polish"));
    CHECK(registry->supports_pair({"english", "polish"}));
    CHECK(!registry->supports_pair({"en", "de"}));

    // Invalid alias / tag checks
    expect_error(registry->register_alias("", "en"), TranslationErrorCode::invalid_argument);
    expect_error(registry->resolve_tag("bad_tag"), TranslationErrorCode::invalid_argument);

    Translator translator(backend, {}, {}, {}, registry);
    // Unregistered pair rejected before touching backend
    expect_error(translator.translate({"Hello", {"en", "de"}}),
                 TranslationErrorCode::unsupported_language_pair);
    expect_error(translator.create_session({"en", "de"}),
                 TranslationErrorCode::unsupported_language_pair);
    expect_error(translator.create_stream({"en", "de"}),
                 TranslationErrorCode::unsupported_language_pair);
    CHECK(backend->state->loads == 0);

    // Aliases resolve cleanly through Translator and TranslationSession
    const auto r = translator.translate({"Hello", {"english", "polish"}});
    CHECK(r && r.value().languages == (LanguagePair{"en", "pl"}));

    auto session = translator.create_session({"polish", "english"}).value();
    CHECK(session.languages() == (LanguagePair{"pl", "en"}));
    CHECK(session.translate("Cześć"));
}

}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"cache_hit_miss_and_bypass", cache_hit_miss_and_bypass},
        {"cache_eviction_lru_and_byte_bounds", cache_eviction_lru_and_byte_bounds},
        {"cache_with_placeholders_and_stream", cache_with_placeholders_and_stream},
        {"cache_concurrency", cache_concurrency},
        {"language_registry_and_aliases", language_registry_and_aliases},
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
