#include <atomic>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "benchmarks/bench_harness.hpp"
#include "breezly.h"
#include "breezly/cache/translation_cache.hpp"
#include "breezly/engine/translation_engine.hpp"
#include "breezly/language/language_detector.hpp"
#include "breezly/streaming/sentence_buffer.hpp"
#include "breezly/text/glossary.hpp"
#include "breezly/text/placeholder_protection.hpp"
#include "breezly/text/sentence_segmenter.hpp"
#include "breezly/text/utf8.hpp"
#include "breezly/translator.hpp"

using namespace breezly;
using namespace breezly::bench;

namespace {

// Zero-overhead pass-through engine for isolating Breezly::Core pipeline & C ABI costs.
class PassthroughModel final : public ITranslationModel {
   public:
    Result<EngineTranslationResult> translate(const EngineTranslationRequest& request,
                                              std::stop_token) override {
        return EngineTranslationResult{std::string(request.text)};
    }
};

class PassthroughEngine final : public ITranslationEngine {
   public:
    EngineDescriptor descriptor() const override {
        return EngineDescriptor{"bench-noop"};
    }
    bool supports(const LanguagePair& languages) const override {
        return languages.source != languages.target;
    }
    Result<ModelDescriptor> resolve_model(const LanguagePair& languages) const override {
        ModelDescriptor desc;
        desc.model_id = languages.source + "-" + languages.target;
        desc.engine_id = "bench-noop";
        desc.version = "1.0";
        desc.supported_pairs = {languages};
        desc.max_concurrency = 1;
        return desc;
    }
    Result<std::unique_ptr<ITranslationModel>> load_model(const ModelDescriptor&,
                                                          std::stop_token) override {
        return std::unique_ptr<ITranslationModel>(std::make_unique<PassthroughModel>());
    }
};

bool c_noop_supports(void*, const char* src, const char* dst) {
    return std::strcmp(src, dst) != 0;
}

bt_status_t c_noop_translate(void*, const char* text, size_t text_len, const char*, const char*,
                             char* out_buf, size_t out_cap, size_t* out_written) {
    *out_written = text_len;
    if (!out_buf || out_cap <= text_len) {
        return BT_ERR_INSUFFICIENT_MEMORY;
    }
    if (text_len > 0) {
        std::memcpy(out_buf, text, text_len);
    }
    out_buf[text_len] = '\0';
    return BT_OK;
}

std::string repeat_to_size(std::string_view unit, std::size_t target_bytes) {
    std::string out;
    out.reserve(target_bytes + unit.size());
    while (out.size() < target_bytes) {
        out.append(unit);
    }
    return out;
}

RunnerConfig parse_args(int argc, char** argv) {
    RunnerConfig cfg;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--json") {
            cfg.json_output = true;
        } else if (arg.starts_with("--filter=")) {
            cfg.filter = std::string(arg.substr(9));
        } else if (arg.starts_with("--iters=")) {
            try {
                const std::string val(arg.substr(8));
                std::size_t pos = 0;
                const unsigned long long parsed = std::stoull(val, &pos);
                if (pos != val.size() || parsed == 0) {
                    throw std::invalid_argument("invalid --iters value");
                }
                cfg.override_iters = static_cast<std::size_t>(parsed);
            } catch (const std::exception&) {
                std::cerr << "Invalid --iters argument: " << arg << '\n';
                std::exit(2);
            }
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: breezly_benchmarks [--filter=<substr>] [--iters=<N>] [--json]\n";
            std::exit(0);
        }
    }
    return cfg;
}

}  // namespace

int main(int argc, char** argv) {
    const RunnerConfig cfg = parse_args(argc, argv);
    std::vector<BenchmarkResult> results;

    auto add = [&](const std::string& name, std::size_t default_iters, std::size_t bytes,
                   auto&& fn) {
        if (!cfg.filter.empty() && name.find(cfg.filter) == std::string::npos) {
            return;
        }
        results.push_back(run_benchmark(name, default_iters, bytes, cfg, fn));
    };

    // 1. UTF-8 validation
    const std::string ascii_64k =
        repeat_to_size("The quick brown fox jumps over the lazy dog 0123456789. ", 64 * 1024);
    const std::string utf8_mixed_64k =
        repeat_to_size("Zażółć gęślą jaźń! 日本語のテスト 🌍 Привіт Київ. ", 64 * 1024);

    add("utf8/is_valid_ascii_64k", 500, ascii_64k.size(),
        [&] { do_not_optimize(is_valid_utf8(ascii_64k)); });
    add("utf8/is_valid_multibyte_64k", 500, utf8_mixed_64k.size(),
        [&] { do_not_optimize(is_valid_utf8(utf8_mixed_64k)); });
    add("utf8/incremental_16b_chunks_64k", 200, utf8_mixed_64k.size(), [&] {
        IncrementalUtf8Validator v;
        bool ok = true;
        for (std::size_t p = 0; p < utf8_mixed_64k.size(); p += 16) {
            const std::size_t len = std::min<std::size_t>(16, utf8_mixed_64k.size() - p);
            ok = ok && v.push(std::string_view(utf8_mixed_64k.data() + p, len));
        }
        ok = ok && v.finish();
        do_not_optimize(ok);
    });

    // 2. Sentence segmentation & SentenceBuffer
    const std::string prose_32k = repeat_to_size(
        "Dr. Smith met Mr. Jones at 3.14 p.m. He said \"Wait... really?\" "
        "Next sentence follows! こんにちは。」次の文。\n\n",
        32 * 1024);
    const DefaultSentenceSegmenter segmenter;
    add("segmenter/default_prose_32k", 500, prose_32k.size(), [&] {
        auto b = segmenter.find_boundaries(prose_32k);
        do_not_optimize(b.size());
    });

    const std::string stream_4k =
        repeat_to_size("Hello world. This is a streamed sentence! Wait... really? ", 4 * 1024);
    add("stream_buf/push_16b_chunks_4k", 300, stream_4k.size(), [&] {
        SentenceBuffer buf(SentenceBufferConfig{.max_buffer_bytes = 1024});
        std::size_t emitted = 0;
        for (std::size_t p = 0; p < stream_4k.size(); p += 16) {
            const std::size_t len = std::min<std::size_t>(16, stream_4k.size() - p);
            auto r = buf.push(std::string_view(stream_4k.data() + p, len));
            emitted += r.value().size();
        }
        emitted += buf.finish().value().size();
        do_not_optimize(emitted);
    });

    const std::string unpunctuated_64k = repeat_to_size("word1234 ", 64 * 1024);
    add("stream_buf/forced_split_64k", 200, unpunctuated_64k.size(), [&] {
        SentenceBuffer buf(SentenceBufferConfig{.max_buffer_bytes = 512});
        auto r1 = buf.push(unpunctuated_64k);
        auto r2 = buf.finish();
        do_not_optimize(r1.value().size() + r2.value().size());
    });

    // 3. PlaceholderProtector
    const std::string rich_4k = repeat_to_size(
        "Player {hero_name} (NPC_042) visited "
        "https://en.wikipedia.org/wiki/C_(programming_language) "
        "with <span class=\"ok\">HP</span> <input disabled> and `run_quest()`. ",
        4 * 1024);
    PlaceholderProtectionOptions pp_opts;
    pp_opts.custom_literals = {"BreezlyEngine", "AllocWarden"};
    const PlaceholderProtector protector(pp_opts);
    add("placeholder/protect_restore_4k", 400, rich_4k.size(), [&] {
        auto p = protector.protect(rich_4k);
        auto r = protector.restore(p.value().text, p.value().spans);
        do_not_optimize(r.value().size());
    });

    // 4. Glossary (small vs large, case-sensitive vs case-insensitive + whole-word + skip_tokens)
    auto make_glossary = [](std::size_t num_rules, bool case_sensitive, bool whole_word) {
        auto g = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
        (void)g->add_rule("Mana", "ManaPL", case_sensitive, whole_word);
        (void)g->add_rule("HP", "PŻ", case_sensitive, whole_word);
        (void)g->add_rule("Dragon", "Smok", case_sensitive, whole_word);
        for (std::size_t i = 3; i < num_rules; ++i) {
            (void)g->add_rule("TermKey" + std::to_string(i), "TerminDocelowy" + std::to_string(i),
                              case_sensitive, whole_word);
        }
        return g;
    };

    const std::string glossary_input_2k = repeat_to_size(
        "The hero used Mana and restored 50 HP before fighting the Dragon in PHP Manager. ", 2048);
    auto g_small_cs = make_glossary(10, true, true);
    auto g_small_ci = make_glossary(10, false, true);
    auto g_large_ci = make_glossary(200, false, true);

    add("glossary/10_rules_cs_whole_2k", 400, glossary_input_2k.size(), [&] {
        auto m = g_small_cs->apply_before_translation(glossary_input_2k);
        auto r = g_small_cs->restore_after_translation(m.value().text, m.value().replacements);
        do_not_optimize(r.value().size());
    });
    add("glossary/10_rules_ci_whole_2k", 400, glossary_input_2k.size(), [&] {
        auto m = g_small_ci->apply_before_translation(glossary_input_2k);
        auto r = g_small_ci->restore_after_translation(m.value().text, m.value().replacements);
        do_not_optimize(r.value().size());
    });
    add("glossary/200_rules_ci_whole_2k", 100, glossary_input_2k.size(), [&] {
        auto m = g_large_ci->apply_before_translation(glossary_input_2k);
        auto r = g_large_ci->restore_after_translation(m.value().text, m.value().replacements);
        do_not_optimize(r.value().size());
    });

    // 5. Language detection
    const HeuristicLanguageDetector detector;
    const std::string det_pl =
        "Dzień dobry, to jest przykładowe zdanie w języku polskim do szybkiego wykrywania języka.";
    const std::string det_en_para = repeat_to_size(
        "On-device neural machine translation runs locally without sending private user text to "
        "external cloud servers. ",
        1024);
    add("lang_detect/short_pl_sentence", 2000, det_pl.size(), [&] {
        auto r = detector.detect(det_pl);
        do_not_optimize(r.value().confidence);
    });
    add("lang_detect/paragraph_en_1k", 1000, det_en_para.size(), [&] {
        auto r = detector.detect(det_en_para);
        do_not_optimize(r.value().confidence);
    });

    // 6. TranslationCache (single-thread hit & 4-thread contention)
    auto cache = std::make_shared<TranslationCache>(
        TranslationCacheConfig{.max_entries = 1024, .max_bytes = 4 * 1024 * 1024});
    const TranslationCacheKey hot_key{{"en", "pl"}, "bench-noop", "en-pl", "1.0", "Hello world!"};
    cache->put(hot_key, "Witaj świecie!");

    add("cache/get_hit_1t", 5000, 0, [&] {
        auto v = cache->get(hot_key);
        do_not_optimize(v.has_value());
    });
    add("cache/get_hit_4t_batch_400", 200, 0, [&] {
        std::vector<std::thread> threads;
        threads.reserve(4);
        std::atomic<std::size_t> hits{0};
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                std::size_t local = 0;
                for (int k = 0; k < 100; ++k) {
                    if (cache->get(hot_key).has_value()) {
                        ++local;
                    }
                }
                hits.fetch_add(local, std::memory_order_relaxed);
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        do_not_optimize(hits.load());
    });

    // 7. End-to-end Pipeline (C++ Translator, Session, Stream) & C ABI
    auto engine = std::make_shared<PassthroughEngine>();
    auto pipe_cache = std::make_shared<TranslationCache>();
    Translator translator(engine, TranslatorConfig{}, {}, pipe_cache);

    TranslationOptions full_opts;
    full_opts.glossary = g_small_ci;
    full_opts.placeholder_protection = PlaceholderProtectionOptions{};
    full_opts.use_cache = false;

    const std::string sentence =
        "Player {hero} used <b>Mana</b> and restored 50 HP at https://example.com/quest.";

    add("pipeline/cpp_full_uncached", 2000, sentence.size(), [&] {
        auto r = translator.translate({sentence, {"en", "pl"}, full_opts});
        do_not_optimize(r.value().text.size());
    });

    TranslationOptions cached_opts = full_opts;
    cached_opts.use_cache = true;
    (void)translator.translate({sentence, {"en", "pl"}, cached_opts});  // prime cache
    add("pipeline/cpp_full_cache_hit", 2000, sentence.size(), [&] {
        auto r = translator.translate({sentence, {"en", "pl"}, cached_opts});
        do_not_optimize(r.value().text.size());
    });

    auto session = translator.create_session({"en", "pl"}, full_opts).value();
    add("pipeline/cpp_session_uncached", 2000, sentence.size(), [&] {
        auto r = session.translate(sentence);
        do_not_optimize(r.value().text.size());
    });

    // C ABI overhead comparison
    bt_engine_vtable_t vtable{};
    vtable.struct_size = sizeof(vtable);
    vtable.engine_id = "c-bench-noop";
    vtable.model_version = "1.0";
    vtable.supports = c_noop_supports;
    vtable.translate = c_noop_translate;
    bt_engine_t* c_engine = nullptr;
    bt_error_t c_err = BT_ERROR_INIT;
    (void)bt_engine_create(&vtable, &c_engine, &c_err);
    bt_translator_t* c_translator = nullptr;
    (void)bt_translator_create(c_engine, nullptr, nullptr, &c_translator, &c_err);
    bt_engine_destroy(c_engine);

    bt_glossary_t* c_glossary = nullptr;
    (void)bt_glossary_create("en", "pl", &c_glossary, &c_err);
    (void)bt_glossary_add_rule_ex(c_glossary, "Mana", "ManaPL", false, true, &c_err);
    (void)bt_glossary_add_rule_ex(c_glossary, "HP", "PŻ", false, true, &c_err);

    bt_translation_options_t c_opts = bt_translation_options_default();
    c_opts.glossary = c_glossary;
    c_opts.placeholder_protection.enabled = true;
    c_opts.use_cache = false;

    add("pipeline/c_api_translate_uncached", 2000, sentence.size(), [&] {
        bt_translation_result_t c_res{};
        bt_error_t err = BT_ERROR_INIT;
        const bt_status_t st =
            bt_translator_translate(c_translator, sentence.data(), sentence.size(), "en", "pl",
                                    &c_opts, nullptr, &c_res, &err);
        do_not_optimize(static_cast<std::size_t>(st));
        bt_translation_result_free(&c_res);
    });

    bt_glossary_destroy(c_glossary);
    bt_translator_destroy(c_translator);

    if (cfg.json_output) {
        print_json(results);
    } else {
        print_table(results);
    }
    return 0;
}
