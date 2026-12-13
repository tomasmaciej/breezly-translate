#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "breezly_translate/engine/model_descriptor.hpp"
#include "breezly_translate/language/language_tag.hpp"
#include "breezly_translate/result.hpp"

namespace breezly_translate::engines {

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

    [[nodiscard]] ModelDescriptor to_descriptor() const;
    [[nodiscard]] bool supports(const LanguagePair& pair) const;
};

// Zero-dependency manifest parser and on-disk artifact verifier for local engine model bundles.
// Manifest format:
//   [model.<model_id>]
//   engine = bergamot
//   version = 1.0
//   pairs = en->pl, pl->en
//   model = models/en-pl/model.intgemm.alphas.bin
//   vocab = models/en-pl/vocab.spm
//   shortlist = models/en-pl/lex.s2t.bin
//   config = models/en-pl/config.yml
//   resident_memory_bytes = 67108864
//   max_concurrency = 1
//   max_input_bytes = 8192
class ModelManifest {
   public:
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
        const ModelPackageEntry& entry);

   private:
    std::vector<ModelPackageEntry> entries_;
};

}  // namespace breezly_translate::engines
