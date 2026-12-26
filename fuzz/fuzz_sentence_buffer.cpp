#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "breezly/streaming/sentence_buffer.hpp"
#include "breezly/text/sentence_segmenter.hpp"
#include "breezly/text/utf8.hpp"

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

    constexpr std::array<std::size_t, 8> kBufferLimits = {0, 1, 3, 4, 8, 32, 128, 4096};
    constexpr std::array<std::size_t, 6> kChunkSizes = {1, 2, 3, 5, 17, 1024};

    const std::size_t max_buffer = kBufferLimits[data[0] % kBufferLimits.size()];
    const std::size_t chunk_size = kChunkSizes[data[1] % kChunkSizes.size()];
    const std::string_view payload(reinterpret_cast<const char*>(data + 2), size - 2);

    breezly::SentenceBuffer buffer(breezly::SentenceBufferConfig{.max_buffer_bytes = max_buffer});
    bool failed = false;
    for (std::size_t pos = 0; pos < payload.size(); pos += chunk_size) {
        const std::size_t len = std::min(chunk_size, payload.size() - pos);
        auto res = buffer.push(payload.substr(pos, len));
        if (!res) {
            failed = true;
            break;
        }
        check(buffer.buffered_bytes() <= max_buffer);
        for (const auto& segment : res.value()) {
            check(!segment.empty());
            check(breezly::is_valid_utf8(segment));
        }
    }

    if (!failed) {
        auto fin = buffer.finish();
        if (fin) {
            check(buffer.buffered_bytes() == 0);
            for (const auto& segment : fin.value()) {
                check(!segment.empty());
                check(breezly::is_valid_utf8(segment));
            }
        }
    }

    // Directly fuzz DefaultSentenceSegmenter on valid UTF-8 inputs and verify boundary invariants.
    if (breezly::is_valid_utf8(payload)) {
        breezly::DefaultSentenceSegmenter segmenter;
        const auto boundaries = segmenter.find_boundaries(payload);
        std::size_t prev = 0;
        for (std::size_t offset : boundaries) {
            check(offset > prev);
            check(offset <= payload.size());
            check(breezly::is_valid_utf8(payload.substr(prev, offset - prev)));
            prev = offset;
        }
    }

    return 0;
}
