#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "breezly_translate/language/language_tag.hpp"

namespace breezly_translate {

struct BackendDescriptor {
    std::string backend_id;
};

struct ModelDescriptor {
    std::string model_id;
    std::string backend_id;
    std::string version;
    std::vector<LanguagePair> supported_pairs;
    std::optional<std::size_t> resident_memory_bytes;
    std::optional<std::size_t> loading_peak_bytes;
    std::optional<std::size_t> workspace_memory_bytes;
    std::size_t max_concurrency = 1;
    std::optional<std::size_t> max_input_bytes;

    [[nodiscard]] bool supports(const LanguagePair& pair) const {
        return std::find(supported_pairs.begin(), supported_pairs.end(), pair) !=
               supported_pairs.end();
    }
};

}  // namespace breezly_translate
