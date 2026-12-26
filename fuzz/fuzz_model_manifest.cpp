#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string_view>

#include "breezly/engines/common/model_manifest.hpp"

namespace {

void check(bool condition) {
    if (!condition) {
        std::abort();
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) {
        return 0;
    }

    const std::array<std::filesystem::path, 4> base_dirs = {
        std::filesystem::path{},
        std::filesystem::path("."),
        std::filesystem::path("/tmp/breezly_fuzz_models"),
        std::filesystem::path("/tmp/breezly_fuzz_models/"),
    };
    const std::filesystem::path& base_dir = base_dirs[data[0] % base_dirs.size()];
    const std::string_view content(reinterpret_cast<const char*>(data + 1), size - 1);

    auto parsed = breezly::engines::ModelManifest::parse(content, base_dir);
    if (!parsed) {
        return 0;
    }

    const auto& manifest = parsed.value();
    check(manifest.empty() == (manifest.size() == 0));
    check(manifest.size() == manifest.entries().size());

    for (const auto& entry : manifest.entries()) {
        check(!entry.model_id.empty());
        check(!entry.engine_id.empty());
        check(!entry.version.empty());
        check(!entry.supported_pairs.empty());
        check(entry.max_concurrency > 0);
        check(!entry.max_input_bytes || *entry.max_input_bytes > 0);

        const auto desc = entry.to_descriptor();
        check(desc.model_id == entry.model_id);
        check(desc.engine_id == entry.engine_id);
        check(desc.version == entry.version);
        check(manifest.find_by_id(entry.engine_id, entry.model_id, entry.version) != nullptr);

        for (const auto& pair : entry.supported_pairs) {
            check(entry.supports(pair));
            check(desc.supports(pair));
            check(manifest.find_for_pair(entry.engine_id, pair) != nullptr);
        }
        (void)manifest.supported_pairs(entry.engine_id);
    }

    return 0;
}
