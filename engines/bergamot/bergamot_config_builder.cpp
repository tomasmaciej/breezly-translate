#include "breezly/engines/bergamot/bergamot_config_builder.hpp"

#include <algorithm>
#include <locale>
#include <sstream>

#include "breezly/text/utf8.hpp"

namespace breezly::engines {
namespace {

std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        const auto uch = static_cast<unsigned char>(ch);
        if (uch >= 'A' && uch <= 'Z') {
            out.push_back(static_cast<char>(uch - 'A' + 'a'));
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::string path_to_generic_utf8(const std::filesystem::path& path) {
    const auto u8 = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

Result<std::string> yaml_quote_path(const std::filesystem::path& path, std::string_view engine_id) {
    const std::string raw = path_to_generic_utf8(path);
    if (raw.empty()) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Bergamot artifact path must not be empty", std::string(engine_id)};
    }
    if (!is_valid_utf8(raw)) {
        return TranslationError{TranslationErrorCode::invalid_utf8,
                                "Bergamot artifact path is not valid UTF-8",
                                std::string(engine_id)};
    }
    std::string quoted;
    quoted.reserve(raw.size() + 2);
    quoted.push_back('"');
    for (char ch : raw) {
        const auto uch = static_cast<unsigned char>(ch);
        if (uch < 0x20 || uch == 0x7F) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "Bergamot artifact path contains control characters",
                                    std::string(engine_id)};
        }
        if (ch == '\\' || ch == '"') {
            quoted.push_back('\\');
        }
        quoted.push_back(ch);
    }
    quoted.push_back('"');
    return quoted;
}

}  // namespace

bool is_valid_bergamot_gemm_precision(std::string_view precision) noexcept {
    for (char ch : precision) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string detect_bergamot_gemm_precision(const std::filesystem::path& model_file) {
    const std::string lower_name = to_ascii_lower(path_to_generic_utf8(model_file.filename()));
    if (lower_name.find("intgemm16") != std::string::npos) {
        return "int16";
    }
    if (lower_name.find("intgemm") != std::string::npos) {
        if (lower_name.find("alphas") != std::string::npos) {
            return "int8shiftAlphaAll";
        }
        return "int8shiftAll";
    }
    return {};
}

Result<std::string> build_bergamot_marian_yaml(const ModelPackageEntry& package,
                                               const BergamotRuntimeConfig& runtime_config) {
    if (runtime_config.workspace_mb == 0 || runtime_config.beam_size == 0 ||
        runtime_config.cpu_threads == 0 || runtime_config.mini_batch_words == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Bergamot runtime_config parameters must be greater than zero",
                                package.engine_id};
    }
    if (!is_valid_bergamot_gemm_precision(runtime_config.gemm_precision)) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Invalid characters in Bergamot gemm_precision", package.engine_id};
    }
    if (package.artifacts.model_file.empty()) {
        return TranslationError{TranslationErrorCode::model_not_found,
                                "Bergamot model entry is missing model weights path",
                                package.engine_id};
    }
    if (package.artifacts.vocab_files.empty()) {
        return TranslationError{TranslationErrorCode::model_not_found,
                                "Bergamot model entry is missing vocabulary path",
                                package.engine_id};
    }

    auto quoted_model = yaml_quote_path(package.artifacts.model_file, package.engine_id);
    if (!quoted_model) {
        return std::move(quoted_model).error();
    }

    std::vector<std::string> quoted_vocabs;
    quoted_vocabs.reserve(std::max<std::size_t>(2, package.artifacts.vocab_files.size()));
    for (const auto& vocab : package.artifacts.vocab_files) {
        auto qv = yaml_quote_path(vocab, package.engine_id);
        if (!qv) {
            return std::move(qv).error();
        }
        quoted_vocabs.push_back(std::move(qv).value());
    }
    // Marian expects source and target vocab entries; duplicate a shared SentencePiece vocab.
    if (quoted_vocabs.size() == 1) {
        quoted_vocabs.push_back(quoted_vocabs.front());
    }

    std::ostringstream yaml;
    // Keep numeric formatting independent of the host application's global std::locale
    // (avoiding thousands separators like "1,024" or "1 024" in YAML integers).
    yaml.imbue(std::locale::classic());
    yaml << "models:\n"
         << "  - " << quoted_model.value() << "\n"
         << "vocabs:\n";
    for (const auto& qv : quoted_vocabs) {
        yaml << "  - " << qv << "\n";
    }

    if (package.artifacts.shortlist_file && !package.artifacts.shortlist_file->empty()) {
        auto quoted_shortlist =
            yaml_quote_path(*package.artifacts.shortlist_file, package.engine_id);
        if (!quoted_shortlist) {
            return std::move(quoted_shortlist).error();
        }
        yaml << "shortlist:\n"
             << "  - " << quoted_shortlist.value() << "\n"
             << "  - false\n";
    }

    const std::string precision = runtime_config.gemm_precision.empty()
                                      ? detect_bergamot_gemm_precision(package.artifacts.model_file)
                                      : runtime_config.gemm_precision;

    // cpu-threads is intentionally 0 here: Bergamot's AsyncService manages the worker thread pool
    // (numWorkers = runtime_config.cpu_threads) with one Marian graph replica per worker.
    yaml << "beam-size: " << runtime_config.beam_size << "\n"
         << "normalize: 1.0\n"
         << "word-penalty: 0\n"
         << "max-length-break: 128\n"
         << "mini-batch-words: " << runtime_config.mini_batch_words << "\n"
         << "workspace: " << runtime_config.workspace_mb << "\n"
         << "max-length-factor: 2.0\n"
         << "skip-cost: true\n"
         << "cpu-threads: 0\n"
         << "quiet: true\n"
         << "quiet-translation: true\n";

    if (!precision.empty()) {
        yaml << "gemm-precision: " << precision << "\n";
    }
    if (runtime_config.html_mode) {
        yaml << "alignment: soft\n";
    }

    return yaml.str();
}

}  // namespace breezly::engines
