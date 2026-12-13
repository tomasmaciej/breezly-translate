#include "engines/common/model_manifest.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "breezly_translate/text/utf8.hpp"

namespace breezly_translate::engines {
namespace {

std::string_view trim(std::string_view sv) noexcept {
    while (!sv.empty() &&
           (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() &&
           (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::vector<std::string_view> split_csv(std::string_view sv) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    while (start <= sv.size()) {
        const std::size_t comma = sv.find(',', start);
        const std::string_view item = trim(
            comma == std::string_view::npos ? sv.substr(start) : sv.substr(start, comma - start));
        if (!item.empty()) {
            out.push_back(item);
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return out;
}

Result<std::size_t> parse_size(std::string_view sv) {
    std::size_t value = 0;
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        return TranslationError{
            TranslationErrorCode::invalid_argument, "Invalid integer value in model manifest", {}};
    }
    return value;
}

std::filesystem::path resolve_path(const std::filesystem::path& base_dir, std::string_view raw) {
    std::filesystem::path p{std::string(raw)};
    if (!base_dir.empty() && p.is_relative()) {
        return base_dir / p;
    }
    return p;
}

Result<LanguagePair> parse_pair(std::string_view raw) {
    const std::size_t arrow = raw.find("->");
    if (arrow == std::string_view::npos) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Expected language pair formatted as 'src->dst' in manifest",
                                {}};
    }
    const std::string_view src_raw = trim(raw.substr(0, arrow));
    const std::string_view dst_raw = trim(raw.substr(arrow + 2));
    auto src = normalize_language_tag(src_raw);
    if (!src) {
        return std::move(src).error();
    }
    auto dst = normalize_language_tag(dst_raw);
    if (!dst) {
        return std::move(dst).error();
    }
    if (src.value() == dst.value()) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Manifest language pair cannot have identical source and target",
                                {}};
    }
    return LanguagePair{std::move(src).value(), std::move(dst).value()};
}

Result<std::monostate> validate_entry(const ModelPackageEntry& entry) {
    if (entry.model_id.empty() || entry.engine_id.empty() || entry.version.empty() ||
        entry.supported_pairs.empty() || entry.max_concurrency == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Incomplete model entry in manifest", entry.engine_id};
    }
    return std::monostate{};
}

}  // namespace

ModelDescriptor ModelPackageEntry::to_descriptor() const {
    ModelDescriptor desc;
    desc.model_id = model_id;
    desc.engine_id = engine_id;
    desc.version = version;
    desc.supported_pairs = supported_pairs;
    desc.resident_memory_bytes = resident_memory_bytes;
    desc.loading_peak_bytes = loading_peak_bytes;
    desc.workspace_memory_bytes = workspace_memory_bytes;
    desc.max_concurrency = max_concurrency;
    desc.max_input_bytes = max_input_bytes;
    return desc;
}

bool ModelPackageEntry::supports(const LanguagePair& pair) const {
    return std::find(supported_pairs.begin(), supported_pairs.end(), pair) != supported_pairs.end();
}

ModelManifest::ModelManifest(std::vector<ModelPackageEntry> entries)
    : entries_(std::move(entries)) {}

Result<ModelManifest> ModelManifest::parse(std::string_view content,
                                           const std::filesystem::path& base_dir) {
    if (!is_valid_utf8(content)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Model manifest is not valid UTF-8", {}};
    }

    std::vector<ModelPackageEntry> entries;
    std::optional<ModelPackageEntry> current;
    std::unordered_set<std::string> seen_ids;

    auto commit_current = [&]() -> Result<std::monostate> {
        if (!current) {
            return std::monostate{};
        }
        auto valid = validate_entry(*current);
        if (!valid) {
            return std::move(valid).error();
        }
        const std::string key =
            current->engine_id + "|" + current->model_id + "|" + current->version;
        if (!seen_ids.insert(key).second) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "Duplicate model entry in manifest", current->engine_id};
        }
        entries.push_back(std::move(*current));
        current.reset();
        return std::monostate{};
    };

    std::size_t pos = 0;
    while (pos <= content.size()) {
        const std::size_t nl = content.find('\n', pos);
        const std::string_view raw_line =
            nl == std::string_view::npos ? content.substr(pos) : content.substr(pos, nl - pos);
        const std::string_view line = trim(raw_line);

        if (!line.empty() && line.front() != '#' && line.front() != ';') {
            if (line.front() == '[' && line.back() == ']') {
                auto committed = commit_current();
                if (!committed) {
                    return std::move(committed).error();
                }
                const std::string_view section = trim(line.substr(1, line.size() - 2));
                constexpr std::string_view kPrefix = "model.";
                if (!section.starts_with(kPrefix) || section.size() == kPrefix.size()) {
                    return TranslationError{TranslationErrorCode::invalid_argument,
                                            "Expected [model.<id>] section header in manifest",
                                            {}};
                }
                ModelPackageEntry next;
                next.model_id = std::string(section.substr(kPrefix.size()));
                current = std::move(next);
            } else {
                if (!current) {
                    return TranslationError{TranslationErrorCode::invalid_argument,
                                            "Key-value entry found outside [model.<id>] section",
                                            {}};
                }
                const std::size_t eq = line.find('=');
                if (eq == std::string_view::npos) {
                    return TranslationError{TranslationErrorCode::invalid_argument,
                                            "Expected 'key = value' line in model manifest",
                                            {}};
                }
                const std::string_view key = trim(line.substr(0, eq));
                const std::string_view val = trim(line.substr(eq + 1));
                if (key.empty() || val.empty()) {
                    return TranslationError{TranslationErrorCode::invalid_argument,
                                            "Empty key or value in model manifest",
                                            {}};
                }
                if (key == "engine") {
                    current->engine_id = std::string(val);
                } else if (key == "version") {
                    current->version = std::string(val);
                } else if (key == "pairs") {
                    for (std::string_view token : split_csv(val)) {
                        auto parsed_pair = parse_pair(token);
                        if (!parsed_pair) {
                            return std::move(parsed_pair).error();
                        }
                        if (!current->supports(parsed_pair.value())) {
                            current->supported_pairs.push_back(std::move(parsed_pair).value());
                        }
                    }
                } else if (key == "model") {
                    current->artifacts.model_file = resolve_path(base_dir, val);
                } else if (key == "vocab") {
                    for (std::string_view token : split_csv(val)) {
                        current->artifacts.vocab_files.push_back(resolve_path(base_dir, token));
                    }
                } else if (key == "shortlist") {
                    current->artifacts.shortlist_file = resolve_path(base_dir, val);
                } else if (key == "config") {
                    current->artifacts.config_file = resolve_path(base_dir, val);
                } else if (key == "extra") {
                    for (std::string_view token : split_csv(val)) {
                        current->artifacts.extra_files.push_back(resolve_path(base_dir, token));
                    }
                } else if (key == "resident_memory_bytes") {
                    auto parsed = parse_size(val);
                    if (!parsed) {
                        return std::move(parsed).error();
                    }
                    current->resident_memory_bytes = parsed.value();
                } else if (key == "loading_peak_bytes") {
                    auto parsed = parse_size(val);
                    if (!parsed) {
                        return std::move(parsed).error();
                    }
                    current->loading_peak_bytes = parsed.value();
                } else if (key == "workspace_memory_bytes") {
                    auto parsed = parse_size(val);
                    if (!parsed) {
                        return std::move(parsed).error();
                    }
                    current->workspace_memory_bytes = parsed.value();
                } else if (key == "max_concurrency") {
                    auto parsed = parse_size(val);
                    if (!parsed) {
                        return std::move(parsed).error();
                    }
                    current->max_concurrency = parsed.value();
                } else if (key == "max_input_bytes") {
                    auto parsed = parse_size(val);
                    if (!parsed) {
                        return std::move(parsed).error();
                    }
                    current->max_input_bytes = parsed.value();
                } else {
                    return TranslationError{TranslationErrorCode::invalid_argument,
                                            "Unknown key in model manifest",
                                            {}};
                }
            }
        }

        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }

    auto committed = commit_current();
    if (!committed) {
        return std::move(committed).error();
    }

    return ModelManifest(std::move(entries));
}

Result<ModelManifest> ModelManifest::load_from_file(const std::filesystem::path& manifest_path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(manifest_path, ec) || ec) {
        return TranslationError{
            TranslationErrorCode::model_not_found, "Model manifest file does not exist", {}};
    }
    std::ifstream input(manifest_path, std::ios::binary);
    if (!input) {
        return TranslationError{
            TranslationErrorCode::model_load_failed, "Unable to open model manifest file", {}};
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return parse(buffer.str(), manifest_path.parent_path());
}

const ModelPackageEntry* ModelManifest::find_for_pair(std::string_view engine_id,
                                                      const LanguagePair& pair) const noexcept {
    for (const auto& entry : entries_) {
        if (entry.engine_id == engine_id && entry.supports(pair)) {
            return &entry;
        }
    }
    return nullptr;
}

const ModelPackageEntry* ModelManifest::find_by_id(std::string_view engine_id,
                                                   std::string_view model_id,
                                                   std::string_view version) const noexcept {
    for (const auto& entry : entries_) {
        if (entry.engine_id == engine_id && entry.model_id == model_id &&
            entry.version == version) {
            return &entry;
        }
    }
    return nullptr;
}

std::vector<LanguagePair> ModelManifest::supported_pairs(std::string_view engine_id) const {
    std::vector<LanguagePair> pairs;
    for (const auto& entry : entries_) {
        if (entry.engine_id != engine_id) {
            continue;
        }
        for (const auto& pair : entry.supported_pairs) {
            if (std::find(pairs.begin(), pairs.end(), pair) == pairs.end()) {
                pairs.push_back(pair);
            }
        }
    }
    return pairs;
}

Result<std::monostate> ModelManifest::validate_artifacts_exist(const ModelPackageEntry& entry) {
    auto check_file = [&](const std::filesystem::path& p,
                          const char* label) -> Result<std::monostate> {
        if (p.empty()) {
            return TranslationError{TranslationErrorCode::model_not_found, label, entry.engine_id};
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(p, ec) || ec) {
            return TranslationError{TranslationErrorCode::model_not_found, label, entry.engine_id};
        }
        return std::monostate{};
    };

    if (auto res = check_file(entry.artifacts.model_file, "Missing model weights file"); !res) {
        return res;
    }
    if (entry.artifacts.vocab_files.empty()) {
        return TranslationError{TranslationErrorCode::model_not_found,
                                "Model entry declares no vocabulary files", entry.engine_id};
    }
    for (const auto& vocab : entry.artifacts.vocab_files) {
        if (auto res = check_file(vocab, "Missing vocabulary file"); !res) {
            return res;
        }
    }
    if (entry.artifacts.shortlist_file) {
        if (auto res = check_file(*entry.artifacts.shortlist_file, "Missing shortlist file");
            !res) {
            return res;
        }
    }
    if (entry.artifacts.config_file) {
        if (auto res = check_file(*entry.artifacts.config_file, "Missing model config file");
            !res) {
            return res;
        }
    }
    for (const auto& extra : entry.artifacts.extra_files) {
        if (auto res = check_file(extra, "Missing extra model artifact file"); !res) {
            return res;
        }
    }
    return std::monostate{};
}

}  // namespace breezly_translate::engines
