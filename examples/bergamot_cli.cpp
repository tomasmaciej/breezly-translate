#include <charconv>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "breezly/cache/translation_cache.hpp"
#include "breezly/engines/bergamot/bergamot_engine.hpp"
#include "breezly/translator.hpp"

using namespace breezly;
using namespace breezly::engines;

namespace {

enum class ParseStatus { ok, help, error };

struct CliArgs {
    std::filesystem::path manifest_path;
    std::string source_lang = "en";
    std::string target_lang = "pl";
    std::size_t threads = 1;
    std::size_t workspace_mb = 64;
    std::size_t beam_size = 1;
    bool html_mode = false;
    bool protect_placeholders = false;
    bool streaming = false;
    bool show_stats = false;
    std::vector<std::pair<std::string, std::string>> glossary_rules;
    std::optional<std::string> text;
};

void print_usage(const char* argv0) {
    std::cerr << "Usage: " << argv0 << " --manifest=<path> [--from=en] [--to=pl] [--threads=1]\n"
              << "       [--workspace-mb=64] [--beam=1] [--html] [--placeholders]\n"
              << "       [--glossary=SRC=DST] [--stream] [--stats] [--text=\"...\"]\n"
              << "If --text is omitted, lines are read interactively from stdin.\n";
}

bool parse_positive_size(std::string_view raw, std::string_view flag, std::size_t& out) {
    std::size_t val = 0;
    const char* begin = raw.data();
    const char* end = raw.data() + raw.size();
    const auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc{} || ptr != end || val == 0) {
        std::cerr << "Invalid value for " << flag << ": '" << raw
                  << "' (expected positive integer)\n";
        return false;
    }
    out = val;
    return true;
}

ParseStatus parse_args(int argc, char** argv, CliArgs& out) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return ParseStatus::help;
        }
        if (arg.starts_with("--manifest=")) {
            out.manifest_path = std::string(arg.substr(11));
        } else if (arg.starts_with("--from=")) {
            out.source_lang = std::string(arg.substr(7));
        } else if (arg.starts_with("--to=")) {
            out.target_lang = std::string(arg.substr(5));
        } else if (arg.starts_with("--threads=")) {
            if (!parse_positive_size(arg.substr(10), "--threads", out.threads)) {
                return ParseStatus::error;
            }
        } else if (arg.starts_with("--workspace-mb=")) {
            if (!parse_positive_size(arg.substr(15), "--workspace-mb", out.workspace_mb)) {
                return ParseStatus::error;
            }
        } else if (arg.starts_with("--beam=")) {
            if (!parse_positive_size(arg.substr(7), "--beam", out.beam_size)) {
                return ParseStatus::error;
            }
        } else if (arg == "--html") {
            out.html_mode = true;
        } else if (arg == "--placeholders") {
            out.protect_placeholders = true;
        } else if (arg == "--stream") {
            out.streaming = true;
        } else if (arg == "--stats") {
            out.show_stats = true;
        } else if (arg.starts_with("--glossary=")) {
            const std::string_view kv = arg.substr(11);
            const std::size_t eq = kv.find('=');
            if (eq == std::string_view::npos || eq == 0 || eq + 1 >= kv.size()) {
                std::cerr << "Invalid --glossary format; expected SRC=DST\n";
                return ParseStatus::error;
            }
            out.glossary_rules.emplace_back(std::string(kv.substr(0, eq)),
                                            std::string(kv.substr(eq + 1)));
        } else if (arg.starts_with("--text=")) {
            out.text = std::string(arg.substr(7));
        } else if (!arg.starts_with("--") && !out.text.has_value()) {
            out.text = std::string(arg);
        } else {
            std::cerr << "Unknown argument: " << arg << "\n";
            print_usage(argv[0]);
            return ParseStatus::error;
        }
    }
    if (out.manifest_path.empty()) {
        std::cerr << "Error: --manifest=<path> is required.\n";
        print_usage(argv[0]);
        return ParseStatus::error;
    }
    return ParseStatus::ok;
}

}  // namespace

int main(int argc, char** argv) {
    CliArgs args;
    const ParseStatus status = parse_args(argc, argv, args);
    if (status == ParseStatus::help) {
        return 0;
    }
    if (status == ParseStatus::error) {
        return 1;
    }

    if (!is_native_bergamot_available()) {
        std::cerr << "Error: Breezly::Bergamot was compiled without BREEZLY_BERGAMOT_SDK_DIR.\n"
                  << "Run ./scripts/setup_bergamot.sh --all and build with "
                     "`cmake --preset bergamot-native`.\n";
        return 2;
    }

    BergamotEngineConfig cfg;
    cfg.manifest_path = args.manifest_path;
    cfg.runtime_config.cpu_threads = args.threads;
    cfg.runtime_config.workspace_mb = args.workspace_mb;
    cfg.runtime_config.beam_size = args.beam_size;
    cfg.runtime_config.html_mode = args.html_mode;

    auto engine_res = BergamotEngine::create(std::move(cfg));
    if (!engine_res) {
        std::cerr << "Failed to initialize BergamotEngine: " << engine_res.error().message << "\n";
        return 1;
    }

    auto cache = std::make_shared<TranslationCache>();
    Translator translator(engine_res.value(), TranslatorConfig{}, {}, cache);

    TranslationOptions opts;
    if (args.protect_placeholders) {
        opts.placeholder_protection = PlaceholderProtectionOptions{};
    }
    if (!args.glossary_rules.empty()) {
        auto glossary = std::make_shared<Glossary>();
        for (const auto& [src, dst] : args.glossary_rules) {
            auto added = glossary->add_rule(src, dst, false, true);
            if (!added) {
                std::cerr << "Invalid glossary rule: " << added.error().message << "\n";
                return 1;
            }
        }
        opts.glossary = std::move(glossary);
    }

    auto translate_one = [&](const std::string& input) -> bool {
        const auto t0 = std::chrono::steady_clock::now();
        bool cached_hit = false;
        if (args.streaming) {
            StreamOptions sopts;
            sopts.translation_options = opts;
            auto stream_res = translator.create_stream({args.source_lang, args.target_lang}, sopts);
            if (!stream_res) {
                std::cerr << "Stream creation failed: " << stream_res.error().message << "\n";
                return false;
            }
            auto stream = std::move(stream_res).value();
            auto pushed = stream.push(input);
            if (!pushed) {
                std::cerr << "Translation failed: " << pushed.error().message << "\n";
                return false;
            }
            auto finished = stream.finish();
            if (!finished) {
                std::cerr << "Translation finish failed: " << finished.error().message << "\n";
                return false;
            }
            bool first = true;
            for (const auto& seg : pushed.value()) {
                if (!first) {
                    std::cout << ' ';
                }
                std::cout << seg.text;
                first = false;
            }
            for (const auto& seg : finished.value()) {
                if (!first) {
                    std::cout << ' ';
                }
                std::cout << seg.text;
                first = false;
            }
            std::cout << '\n';
        } else {
            auto res = translator.translate({input, {args.source_lang, args.target_lang}, opts});
            if (!res) {
                std::cerr << "Translation failed: " << res.error().message << "\n";
                return false;
            }
            cached_hit = res.value().from_cache;
            std::cout << res.value().text << '\n';
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (args.show_stats) {
            const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            std::cerr << std::fixed << std::setprecision(2) << "[breezly/bergamot] " << ms << " ms";
            if (!args.streaming) {
                std::cerr << (cached_hit ? " (cache hit)" : " (engine)");
            }
            std::cerr << '\n';
        }
        return true;
    };

    if (args.text.has_value()) {
        return translate_one(*args.text) ? 0 : 1;
    }

    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) {
            continue;
        }
        if (!translate_one(line)) {
            return 1;
        }
    }
    return 0;
}
