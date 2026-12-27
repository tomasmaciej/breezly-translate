#include "breezly/engines/common/model_manifest.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <new>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "breezly/text/utf8.hpp"

namespace breezly::engines {
namespace {

bool has_control_char(std::string_view sv) noexcept {
    for (char ch : sv) {
        const auto uch = static_cast<unsigned char>(ch);
        if (uch < 0x20 || uch == 0x7F) {
            return true;
        }
    }
    return false;
}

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

std::string_view strip_inline_comment(std::string_view line) noexcept {
    for (std::size_t i = 0; i < line.size(); ++i) {
        if ((line[i] == '#' || line[i] == ';') &&
            (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t')) {
            return trim(line.substr(0, i));
        }
    }
    return line;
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

std::filesystem::path strip_trailing_empty(std::filesystem::path p) {
    p = p.lexically_normal();
    while (p.has_relative_path() && p.filename().empty()) {
        p = p.parent_path();
    }
    return p;
}

bool has_parent_traversal_segment(const std::filesystem::path& p) {
    for (const auto& part : p) {
        if (part == "..") {
            return true;
        }
    }
    return false;
}

bool is_within_base_dir(const std::filesystem::path& base_dir,
                        const std::filesystem::path& candidate) {
    const std::filesystem::path norm_base = strip_trailing_empty(base_dir);
    const std::filesystem::path norm_cand = strip_trailing_empty(candidate);
    const std::filesystem::path rel = norm_cand.lexically_relative(norm_base);
    if (rel.empty() || rel == ".") {
        return false;
    }
    const auto first = *rel.begin();
    return first != "..";
}

Result<std::filesystem::path> resolve_path(const std::filesystem::path& base_dir,
                                           std::string_view raw) {
    if (has_control_char(raw)) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Artifact path must not contain control characters",
                                {}};
    }
    const std::u8string_view u8_raw(reinterpret_cast<const char8_t*>(raw.data()), raw.size());
    std::filesystem::path p(u8_raw);
    if (!base_dir.empty()) {
        if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "Absolute artifact path is not permitted in relative manifest",
                                    {}};
        }
        // Reject any '..' component explicitly (even when lexically cancelling like
        // "dir/../../base/file") to prevent symlink-assisted traversal / TOCTOU escapes.
        if (has_parent_traversal_segment(p)) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "Artifact path must not contain parent directory segments",
                                    {}};
        }
        std::filesystem::path combined = base_dir / p;
        if (!is_within_base_dir(base_dir, combined)) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "Artifact path escapes manifest base directory",
                                    {}};
        }
        return combined;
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
    if (has_control_char(entry.model_id) || has_control_char(entry.engine_id) ||
        has_control_char(entry.version)) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Manifest identifier fields must not contain control characters",
                                entry.engine_id};
    }
    if (entry.max_input_bytes && *entry.max_input_bytes == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Manifest max_input_bytes must be greater than zero",
                                entry.engine_id};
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
    try {
        if (content.size() > kMaxManifestBytes) {
            return TranslationError{TranslationErrorCode::input_too_large,
                                    "Model manifest exceeds maximum allowed size",
                                    {}};
        }
        if (!is_valid_utf8(content)) {
            return TranslationError{
                TranslationErrorCode::invalid_utf8, "Model manifest is not valid UTF-8", {}};
        }
        // Strip optional UTF-8 BOM (EF BB BF) commonly emitted by Windows editors.
        if (content.starts_with("\xEF\xBB\xBF")) {
            content.remove_prefix(3);
        }

        std::vector<ModelPackageEntry> entries;
        std::optional<ModelPackageEntry> current;
        std::unordered_set<std::string> seen_ids;
        std::unordered_set<std::string> seen_keys;

        auto commit_current = [&]() -> Result<std::monostate> {
            if (!current) {
                return std::monostate{};
            }
            auto valid = validate_entry(*current);
            if (!valid) {
                return std::move(valid).error();
            }
            // Control characters (including '\0') are rejected above, so '\0' cannot collide.
            std::string key;
            key.reserve(current->engine_id.size() + current->model_id.size() +
                        current->version.size() + 2);
            key.append(current->engine_id);
            key.push_back('\0');
            key.append(current->model_id);
            key.push_back('\0');
            key.append(current->version);
            if (!seen_ids.insert(std::move(key)).second) {
                return TranslationError{TranslationErrorCode::invalid_argument,
                                        "Duplicate model entry in manifest", current->engine_id};
            }
            entries.push_back(std::move(*current));
            current.reset();
            seen_keys.clear();
            return std::monostate{};
        };

        std::size_t pos = 0;
        while (pos <= content.size()) {
            const std::size_t nl = content.find('\n', pos);
            const std::string_view raw_line =
                nl == std::string_view::npos ? content.substr(pos) : content.substr(pos, nl - pos);
            const std::string_view line = strip_inline_comment(trim(raw_line));

            if (!line.empty()) {
                if (line.front() == '[' && line.back() == ']') {
                    auto committed = commit_current();
                    if (!committed) {
                        return std::move(committed).error();
                    }
                    const std::string_view section = trim(line.substr(1, line.size() - 2));
                    constexpr std::string_view kPrefix = "model.";
                    if (!section.starts_with(kPrefix) || section.size() == kPrefix.size() ||
                        section.find('[') != std::string_view::npos ||
                        section.find(']') != std::string_view::npos) {
                        return TranslationError{TranslationErrorCode::invalid_argument,
                                                "Expected [model.<id>] section header in manifest",
                                                {}};
                    }
                    const std::string_view model_id = section.substr(kPrefix.size());
                    if (has_control_char(model_id)) {
                        return TranslationError{
                            TranslationErrorCode::invalid_argument,
                            "Manifest model_id must not contain control characters",
                            {}};
                    }
                    ModelPackageEntry next;
                    next.model_id = std::string(model_id);
                    next.base_dir = base_dir;
                    current = std::move(next);
                    seen_keys.clear();
                } else {
                    if (!current) {
                        return TranslationError{
                            TranslationErrorCode::invalid_argument,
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
                    if (has_control_char(key) || has_control_char(val)) {
                        return TranslationError{
                            TranslationErrorCode::invalid_argument,
                            "Manifest key/value must not contain control characters",
                            {}};
                    }
                    if (!seen_keys.emplace(key).second) {
                        return TranslationError{TranslationErrorCode::invalid_argument,
                                                "Duplicate key in model manifest section",
                                                {}};
                    }
                    if (key == "engine") {
                        current->engine_id = std::string(val);
                    } else if (key == "version") {
                        current->version = std::string(val);
                    } else if (key == "pairs") {
                        const auto tokens = split_csv(val);
                        if (tokens.empty()) {
                            return TranslationError{TranslationErrorCode::invalid_argument,
                                                    "Manifest 'pairs' must contain at least one "
                                                    "pair",
                                                    {}};
                        }
                        for (std::string_view token : tokens) {
                            auto parsed_pair = parse_pair(token);
                            if (!parsed_pair) {
                                return std::move(parsed_pair).error();
                            }
                            if (!current->supports(parsed_pair.value())) {
                                current->supported_pairs.push_back(std::move(parsed_pair).value());
                            }
                        }
                    } else if (key == "model") {
                        auto resolved = resolve_path(base_dir, val);
                        if (!resolved) {
                            return std::move(resolved).error();
                        }
                        current->artifacts.model_file = std::move(resolved).value();
                    } else if (key == "vocab") {
                        const auto tokens = split_csv(val);
                        if (tokens.empty()) {
                            return TranslationError{TranslationErrorCode::invalid_argument,
                                                    "Manifest 'vocab' must contain at least one "
                                                    "path",
                                                    {}};
                        }
                        for (std::string_view token : tokens) {
                            auto resolved = resolve_path(base_dir, token);
                            if (!resolved) {
                                return std::move(resolved).error();
                            }
                            current->artifacts.vocab_files.push_back(std::move(resolved).value());
                        }
                    } else if (key == "shortlist") {
                        auto resolved = resolve_path(base_dir, val);
                        if (!resolved) {
                            return std::move(resolved).error();
                        }
                        current->artifacts.shortlist_file = std::move(resolved).value();
                    } else if (key == "config") {
                        auto resolved = resolve_path(base_dir, val);
                        if (!resolved) {
                            return std::move(resolved).error();
                        }
                        current->artifacts.config_file = std::move(resolved).value();
                    } else if (key == "extra") {
                        const auto tokens = split_csv(val);
                        if (tokens.empty()) {
                            return TranslationError{TranslationErrorCode::invalid_argument,
                                                    "Manifest 'extra' must contain at least one "
                                                    "path",
                                                    {}};
                        }
                        for (std::string_view token : tokens) {
                            auto resolved = resolve_path(base_dir, token);
                            if (!resolved) {
                                return std::move(resolved).error();
                            }
                            current->artifacts.extra_files.push_back(std::move(resolved).value());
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
    } catch (const std::bad_alloc&) {
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Model manifest allocation failed", {}};
    } catch (...) {
        return TranslationError{TranslationErrorCode::internal_error,
                                "Unexpected exception while parsing model manifest",
                                {}};
    }
}

Result<ModelManifest> ModelManifest::load_from_file(const std::filesystem::path& manifest_path) {
    try {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(manifest_path, ec) || ec) {
            return TranslationError{
                TranslationErrorCode::model_not_found, "Model manifest file does not exist", {}};
        }
        const auto file_size = std::filesystem::file_size(manifest_path, ec);
        if (ec) {
            return TranslationError{TranslationErrorCode::model_load_failed,
                                    "Unable to inspect model manifest file size",
                                    {}};
        }
        if (file_size > kMaxManifestBytes) {
            return TranslationError{TranslationErrorCode::input_too_large,
                                    "Model manifest file exceeds maximum allowed size",
                                    {}};
        }
        std::ifstream input(manifest_path, std::ios::binary);
        if (!input) {
            return TranslationError{
                TranslationErrorCode::model_load_failed, "Unable to open model manifest file", {}};
        }
        std::string content;
        content.reserve(static_cast<std::size_t>(file_size));
        char chunk[4096];
        while (input.read(chunk, sizeof(chunk)) || input.gcount() > 0) {
            const auto got = static_cast<std::size_t>(input.gcount());
            if (content.size() + got > kMaxManifestBytes) {
                return TranslationError{TranslationErrorCode::input_too_large,
                                        "Model manifest file exceeds maximum allowed size",
                                        {}};
            }
            content.append(chunk, got);
        }
        if (input.bad()) {
            return TranslationError{TranslationErrorCode::model_load_failed,
                                    "I/O error while reading model manifest file",
                                    {}};
        }
        std::error_code abs_ec;
        const std::filesystem::path abs_manifest = std::filesystem::absolute(manifest_path, abs_ec);
        const std::filesystem::path base_dir =
            (!abs_ec && abs_manifest.has_parent_path())
                ? abs_manifest.parent_path()
                : (manifest_path.has_parent_path() ? manifest_path.parent_path()
                                                   : std::filesystem::path("."));
        return parse(content, base_dir);
    } catch (const std::bad_alloc&) {
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Model manifest allocation failed", {}};
    } catch (...) {
        return TranslationError{TranslationErrorCode::model_load_failed,
                                "Unexpected exception while reading model manifest file",
                                {}};
    }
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

Result<std::monostate> ModelManifest::validate_artifacts_exist(const ModelPackageEntry& entry,
                                                               ArtifactValidationOptions options) {
    std::filesystem::path canonical_base;
    if (!entry.base_dir.empty()) {
        std::error_code base_ec;
        canonical_base = std::filesystem::weakly_canonical(entry.base_dir, base_ec);
        if (base_ec) {
            return TranslationError{TranslationErrorCode::model_not_found,
                                    "Manifest base directory is inaccessible", entry.engine_id};
        }
    }

    auto check_file = [&](const std::filesystem::path& p,
                          const char* label) -> Result<std::monostate> {
        if (p.empty()) {
            return TranslationError{TranslationErrorCode::model_not_found, label, entry.engine_id};
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(p, ec) || ec) {
            return TranslationError{TranslationErrorCode::model_not_found, label, entry.engine_id};
        }
        if (!canonical_base.empty()) {
            const std::filesystem::path canonical_p = std::filesystem::weakly_canonical(p, ec);
            if (ec || !is_within_base_dir(canonical_base, canonical_p)) {
                return TranslationError{TranslationErrorCode::invalid_argument,
                                        "Model artifact resolves outside manifest base directory",
                                        entry.engine_id};
            }
        }
        return std::monostate{};
    };

    if (auto res = check_file(entry.artifacts.model_file, "Missing model weights file"); !res) {
        return res;
    }
    if (options.require_vocab_files && entry.artifacts.vocab_files.empty()) {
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

}  // namespace breezly::engines
