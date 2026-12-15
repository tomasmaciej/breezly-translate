#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "breezly/engine/model_descriptor.hpp"
#include "breezly/language/language_tag.hpp"
#include "breezly/result.hpp"

namespace breezly::engines {

struct ModelArtifactSpec {
    std::filesystem::path model_file;
    std::vector<std::filesystem::path> vocab_files;
    std::optional<std::filesystem::path> shortlist_file;
    std::optional<std::filesystem::path> config_file;
    std::vector<std::filesystem::path> extra_files;
};

struct ModelPackageEntry {
    std::string model_id;
    std::string engine_id;
    std::string version;
    std::vector<LanguagePair> supported_pairs;
    ModelArtifactSpec artifacts;
    std::optional<std::size_t> resident_memory_bytes;
    std::optional<std::size_t> loading_peak_bytes;
    std::optional<std::size_t> workspace_memory_bytes;
    std::size_t max_concurrency = 1;
    std::optional<std::size_t> max_input_bytes;
    std::filesystem::path base_dir;

    [[nodiscard]] ModelDescriptor to_descriptor() const;
    [[nodiscard]] bool supports(const LanguagePair& pair) const;
};

struct ArtifactValidationOptions {
    bool require_vocab_files = true;
};

// Zero-dependency manifest parser and on-disk artifact verifier for local engine model bundles.
class ModelManifest {
   public:
    static constexpr std::size_t kMaxManifestBytes = 1024 * 1024;  // 1 MiB

    ModelManifest() = default;
    explicit ModelManifest(std::vector<ModelPackageEntry> entries);

    [[nodiscard]] static Result<ModelManifest> parse(std::string_view content,
                                                     const std::filesystem::path& base_dir = {});
    [[nodiscard]] static Result<ModelManifest> load_from_file(
        const std::filesystem::path& manifest_path);

    [[nodiscard]] bool empty() const noexcept {
        return entries_.empty();
    }
    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }
    [[nodiscard]] const std::vector<ModelPackageEntry>& entries() const noexcept {
        return entries_;
    }

    [[nodiscard]] const ModelPackageEntry* find_for_pair(std::string_view engine_id,
                                                         const LanguagePair& pair) const noexcept;
    [[nodiscard]] const ModelPackageEntry* find_by_id(std::string_view engine_id,
                                                      std::string_view model_id,
                                                      std::string_view version) const noexcept;
    [[nodiscard]] std::vector<LanguagePair> supported_pairs(std::string_view engine_id) const;

    [[nodiscard]] static Result<std::monostate> validate_artifacts_exist(
        const ModelPackageEntry& entry, ArtifactValidationOptions options = {});

   private:
    std::vector<ModelPackageEntry> entries_;
};

}  // namespace breezly::engines
