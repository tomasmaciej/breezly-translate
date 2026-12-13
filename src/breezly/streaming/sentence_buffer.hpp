#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "breezly/result.hpp"
#include "breezly/text/sentence_segmenter.hpp"
#include "breezly/text/utf8.hpp"

namespace breezly {

struct SentenceBufferConfig {
    std::size_t max_buffer_bytes = 4096;
};

// Buffers streamed UTF-8 chunks, validates UTF-8 incrementally, emits complete sentences,
// and enforces a bounded buffer size with UTF-8-safe forced splits.
class SentenceBuffer {
   public:
    explicit SentenceBuffer(SentenceBufferConfig config = {},
                            std::shared_ptr<const ISentenceSegmenter> segmenter = {});

    [[nodiscard]] Result<std::vector<std::string>> push(std::string_view chunk);
    [[nodiscard]] Result<std::vector<std::string>> finish();

    void clear() noexcept;
    [[nodiscard]] std::size_t buffered_bytes() const noexcept {
        return buffer_.size() - read_offset_;
    }

   private:
    void compact() noexcept;

    SentenceBufferConfig config_;
    std::shared_ptr<const ISentenceSegmenter> segmenter_;
    IncrementalUtf8Validator utf8_;
    std::string buffer_;
    std::size_t read_offset_ = 0;
};

}  // namespace breezly
