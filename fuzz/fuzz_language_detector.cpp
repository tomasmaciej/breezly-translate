#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string_view>
#include <vector>

#include "breezly/language/language_detector.hpp"

namespace {

void check(bool condition) {
    if (!condition) {
        std::abort();
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 2) {
        return 0;
    }

    const std::uint8_t opt_byte = data[0];
    const std::uint8_t allow_mode = data[1] % 6U;
    const std::string_view text(reinterpret_cast<const char*>(data + 2), size - 2);

    breezly::LanguageDetectionOptions opts;
    opts.max_candidates = opt_byte & 0x03U;  // Exercises 0 (invalid) as well as 1..3.
    const std::array<float, 6> kMinConfs = {
        0.0f, 0.25f, 0.5f, 0.9f, 1.5f, std::numeric_limits<float>::quiet_NaN(),
    };
    opts.min_confidence = kMinConfs[(opt_byte >> 2) % kMinConfs.size()];

    switch (allow_mode) {
        case 0:
            break;
        case 1:
            opts.allowed_languages = {"en-US", "en-GB"};
            break;
        case 2:
            opts.allowed_languages = {"en-US", "en-GB", "en-AU", "pl"};
            break;
        case 3:
            opts.allowed_languages = {"ru", "uk", "ar", "hi"};
            break;
        case 4:
            opts.allowed_languages = {"en", "pl", "de", "fr", "es", "it", "pt", "ja", "zh", "ko"};
            break;
        default:
            opts.allowed_languages = {"bad_tag"};
            break;
    }

    breezly::HeuristicLanguageDetector detector;
    auto res = detector.detect(text, opts);
    if (!res) {
        return 0;
    }

    const auto& det = res.value();
    check(!std::isnan(det.confidence));
    check(det.confidence >= 0.0f && det.confidence <= 1.0f);
    check(det.candidates.size() <= opts.max_candidates);

    if (det.language == "und") {
        check(!det.is_reliable);
        check(det.candidates.empty());
    } else {
        check(!det.candidates.empty());
        check(det.candidates.front().language == det.language);
        float sum = 0.0f;
        float prev = 1.01f;
        for (const auto& cand : det.candidates) {
            check(!std::isnan(cand.confidence));
            check(cand.confidence >= 0.0f && cand.confidence <= 1.0f);
            check(cand.confidence <= prev + 1e-6f);
            prev = cand.confidence;
            sum += cand.confidence;
        }
        check(sum <= 1.01f);
        if (det.is_reliable) {
            check(det.confidence >= opts.min_confidence);
        }
    }

    return 0;
}
