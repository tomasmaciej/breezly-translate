#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

void cache_hit_miss_and_bypass() {
    auto engine = std::make_shared<MockEngine>();
    engine->state->on_translate = [](const auto& req, auto) -> Result<EngineTranslationResult> {
        return EngineTranslationResult{"PL:" + std::string(req.text)};
    };
    auto cache = std::make_shared<TranslationCache>();
    Translator translator(engine, {}, {}, cache);

    const auto r1 = translator.translate({"Hello", {"en", "pl"}});
    CHECK(r1 && r1.value().text == "PL:Hello" && !r1.value().from_cache);
    CHECK(engine->state->calls == 1);

    const auto r2 = translator.translate({"Hello", {"EN", "PL"}});
    CHECK(r2 && r2.value().text == "PL:Hello" && r2.value().from_cache);
    CHECK(engine->state->calls == 1);

    // Explicit cache bypass on request
    const auto r3 =
        translator.translate({"Hello", {"en", "pl"}, TranslationOptions{.use_cache = false}});
    CHECK(r3 && r3.value().text == "PL:Hello" && !r3.value().from_cache);
    CHECK(engine->state->calls == 2);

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
    auto engine = std::make_shared<MockEngine>();
    engine->state->on_translate = [](const auto& req, auto) -> Result<EngineTranslationResult> {
        return EngineTranslationResult{"Witaj " + std::string(req.text)};
    };
    auto cache = std::make_shared<TranslationCache>();
    Translator translator(engine, {}, {}, cache);

    TranslationOptions opts;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    // Different player names produce the same prepared_text ("__BREEZLY_PH_0__") -> cache hit!
    const auto r1 = translator.translate({"{alice}", {"en", "pl"}, opts});
    const auto r2 = translator.translate({"{bob}", {"en", "pl"}, opts});
    CHECK(r1 && r1.value().text == "Witaj {alice}" && !r1.value().from_cache);
    CHECK(r2 && r2.value().text == "Witaj {bob}" && r2.value().from_cache);
    CHECK(engine->state->calls == 1);

    // Stream shares the same cache across repeated sentences
    auto stream = translator.create_stream({"en", "pl"}, {.translation_options = opts}).value();
    auto s1 = stream.push("{charlie}. ");
    CHECK(s1 && s1.value().size() == 1);
    CHECK(s1.value()[0].text == "Witaj {charlie}.");
    CHECK(engine->state->calls == 2);

    auto s2 = stream.push("{dana}. ");
    CHECK(s2 && s2.value().size() == 1);
    CHECK(s2.value()[0].text == "Witaj {dana}.");
    CHECK(s2.value()[0].from_cache);
    CHECK(engine->state->calls == 2);
    CHECK(stream.finish());
}

void cache_concurrency() {
    auto engine = std::make_shared<MockEngine>();
    auto cache = std::make_shared<TranslationCache>(
        TranslationCacheConfig{.max_entries = 8, .max_bytes = 4096});
    Translator translator(engine, {}, {}, cache);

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
    auto engine = std::make_shared<MockEngine>();
    auto reg_res =
        LanguageRegistry::from_engine(*engine, {{"en", "pl"}, {"pl", "en"}, {"en", "ja"}});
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

    Translator translator(engine, {}, {}, {}, registry);
    // Unregistered pair rejected before touching engine
    expect_error(translator.translate({"Hello", {"en", "de"}}),
                 TranslationErrorCode::unsupported_language_pair);
    expect_error(translator.create_session({"en", "de"}),
                 TranslationErrorCode::unsupported_language_pair);
    expect_error(translator.create_stream({"en", "de"}),
                 TranslationErrorCode::unsupported_language_pair);
    CHECK(engine->state->loads == 0);

    // Aliases resolve cleanly through Translator and TranslationSession
    const auto r = translator.translate({"Hello", {"english", "polish"}});
    CHECK(r && r.value().languages == (LanguagePair{"en", "pl"}));

    auto session = translator.create_session({"polish", "english"}).value();
    CHECK(session.languages() == (LanguagePair{"pl", "en"}));
    CHECK(session.translate("Cześć"));

    LanguageRegistry alias_reg;
    CHECK(alias_reg.register_alias("pol", "pl"));
    const auto reg_pair = alias_reg.register_pair({"en", "pol"});
    CHECK(reg_pair && reg_pair.value() == (LanguagePair{"en", "pl"}));
    CHECK(alias_reg.supports_pair({"en", "pol"}));
    CHECK(alias_reg.supports_pair({"en", "pl"}));
    CHECK(alias_reg.register_language("pol", "Polish"));
    CHECK(alias_reg.display_name("pl") == "Polish");
    CHECK(alias_reg.display_name("pol") == "Polish");

    LanguageRegistry rev_reg;
    CHECK(rev_reg.register_pair({"en", "pol"}));
    CHECK(rev_reg.register_alias("pol", "pl"));
    CHECK(rev_reg.supports_pair({"en", "pl"}));
    CHECK(rev_reg.supports_pair({"en", "pol"}));

    // R2-04 & N6: chained aliases rewritten, self-pairs dropped, reserved 'auto' rejected
    LanguageRegistry chain_reg;
    CHECK(chain_reg.register_alias("polish", "pol"));
    CHECK(chain_reg.register_pair({"en", "pol"}));
    CHECK(chain_reg.register_pair({"pol", "pl"}));
    CHECK(chain_reg.register_alias("pol", "pl"));
    auto resolved_chain = chain_reg.resolve_tag("polish");
    CHECK(resolved_chain && resolved_chain.value() == "pl");
    CHECK(chain_reg.has_language("polish"));
    CHECK(chain_reg.supports_pair({"en", "polish"}));
    CHECK(!chain_reg.supports_pair({"pl", "pl"}));
    expect_error(chain_reg.register_alias("auto", "en"), TranslationErrorCode::invalid_argument);
    expect_error(chain_reg.register_alias("AUTO", "en"), TranslationErrorCode::invalid_argument);
}

void cache_no_poisoning() {
    auto engine = std::make_shared<MockEngine>();
    bool corrupt_next = true;
    engine->state->on_translate = [&](const auto& req, auto) -> Result<EngineTranslationResult> {
        if (corrupt_next) {
            return EngineTranslationResult{"corrupted without token"};
        }
        return EngineTranslationResult{"OK:" + std::string(req.text)};
    };

    auto cache = std::make_shared<TranslationCache>();
    Translator translator(engine, TranslatorConfig{.max_input_bytes = 1024, .max_output_bytes = 64},
                          {}, cache);

    TranslationOptions opts;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    // First call fails placeholder restoration -> must NOT poison cache
    expect_error(translator.translate({"Hello {player}", {"en", "pl"}, opts}),
                 TranslationErrorCode::placeholder_corrupted);
    CHECK(cache->stats().entries == 0);

    // Retry with healthy engine succeeds and populates cache
    corrupt_next = false;
    const auto ok = translator.translate({"Hello {player}", {"en", "pl"}, opts});
    CHECK(ok && ok.value().text == "OK:Hello {player}" && !ok.value().from_cache);
    CHECK(cache->stats().entries == 1);

    // Output exceeding max_output_bytes must also NOT poison cache
    engine->state->on_translate = [](const auto&, auto) -> Result<EngineTranslationResult> {
        return EngineTranslationResult{std::string(128, 'x')};
    };
    expect_error(translator.translate({"Big", {"en", "pl"}}),
                 TranslationErrorCode::translation_failed);
    CHECK(cache->stats().entries == 1);
}

void cache_byte_bound_zero_and_overwrite() {
    const LanguagePair pair{"en", "pl"};

    // Zero-capacity cache never stores entries and records misses
    TranslationCache zero_cache(TranslationCacheConfig{.max_entries = 0, .max_bytes = 1024});
    zero_cache.put({pair, "mock", "m", "1", "a"}, "b");
    CHECK(zero_cache.get({pair, "mock", "m", "1", "a"}) == std::nullopt);
    CHECK(zero_cache.stats().entries == 0 && zero_cache.stats().misses == 1);

    TranslationCache probe_cache(TranslationCacheConfig{.max_entries = 10, .max_bytes = 65536});
    probe_cache.put({pair, "mock", "m", "1", "1234567890"}, "aaaaaaaaaa");
    const std::size_t one_entry_bytes = probe_cache.stats().bytes;
    CHECK(one_entry_bytes > 30);

    TranslationCache byte_cache(
        TranslationCacheConfig{.max_entries = 100, .max_bytes = one_entry_bytes + 16});
    byte_cache.put({pair, "mock", "m", "1", "1234567890"}, "aaaaaaaaaa");
    CHECK(byte_cache.stats().entries == 1);
    byte_cache.put({pair, "mock", "m", "1", "abcdefghij"}, "bbbbbbbbbb");
    CHECK(byte_cache.stats().entries == 1);
    CHECK(byte_cache.stats().evictions == 1);
    CHECK(byte_cache.get({pair, "mock", "m", "1", "1234567890"}) == std::nullopt);
    CHECK(byte_cache.get({pair, "mock", "m", "1", "abcdefghij"}) == "bbbbbbbbbb");

    // Overwrite updates current_bytes_ accurately
    const std::size_t bytes_before = byte_cache.stats().bytes;
    byte_cache.put({pair, "mock", "m", "1", "abcdefghij"}, "b");
    CHECK(byte_cache.stats().entries == 1);
    CHECK(byte_cache.stats().bytes < bytes_before);
    CHECK(byte_cache.get({pair, "mock", "m", "1", "abcdefghij"}) == "b");
}

}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"cache_hit_miss_and_bypass", cache_hit_miss_and_bypass},
        {"cache_eviction_lru_and_byte_bounds", cache_eviction_lru_and_byte_bounds},
        {"cache_with_placeholders_and_stream", cache_with_placeholders_and_stream},
        {"cache_concurrency", cache_concurrency},
        {"language_registry_and_aliases", language_registry_and_aliases},
        {"cache_no_poisoning", cache_no_poisoning},
        {"cache_byte_bound_zero_and_overwrite", cache_byte_bound_zero_and_overwrite},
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
