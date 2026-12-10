#include "breezly_translate/streaming/sentence_buffer.hpp"

#include <utility>

namespace breezly_translate {
namespace {

bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

std::string_view trim_ascii_whitespace(std::string_view text) noexcept {
    std::size_t start = 0;
    while (start < text.size() && is_ascii_space(text[start])) {
        ++start;
    }
    std::size_t end = text.size();
    while (end > start && is_ascii_space(text[end - 1])) {
        --end;
    }
    return text.substr(start, end - start);
}

void append_if_non_empty(std::vector<std::string>& out, std::string_view segment) {
    const std::string_view trimmed = trim_ascii_whitespace(segment);
    if (!trimmed.empty()) {
        out.emplace_back(trimmed);
    }
}

}  // namespace

SentenceBuffer::SentenceBuffer(SentenceBufferConfig config,
                               std::shared_ptr<const ISentenceSegmenter> segmenter)
    : config_(config),
      segmenter_(segmenter ? std::move(segmenter) : std::make_shared<DefaultSentenceSegmenter>()) {}

Result<std::vector<std::string>> SentenceBuffer::push(std::string_view chunk) {
    if (config_.max_buffer_bytes == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Buffer max_buffer_bytes must be greater than zero",
                                {}};
    }
    if (!utf8_.push(chunk)) {
        clear();
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Streamed input is not valid UTF-8", {}};
    }
    buffer_.append(chunk);

    std::vector<std::string> emitted;
    const std::size_t valid_len = buffer_.size() - utf8_.pending_bytes();
    if (valid_len > 0) {
        const std::string_view valid_view(buffer_.data(), valid_len);
        const auto boundaries = segmenter_->find_boundaries(valid_view);
        std::size_t consumed = 0;
        for (std::size_t boundary : boundaries) {
            if (boundary > consumed && boundary <= valid_len) {
                append_if_non_empty(emitted, valid_view.substr(consumed, boundary - consumed));
                consumed = boundary;
            }
        }
        if (consumed > 0) {
            buffer_.erase(0, consumed);
        }
    }

    // Enforce bounded buffer size with UTF-8-safe forced splits.
    while (buffer_.size() > config_.max_buffer_bytes) {
        const std::size_t valid_available = buffer_.size() - utf8_.pending_bytes();
        if (valid_available == 0) {
            clear();
            return TranslationError{TranslationErrorCode::input_too_large,
                                    "Stream buffer limit too small for UTF-8 code point",
                                    {}};
        }
        const std::size_t max_cut =
            valid_available < config_.max_buffer_bytes ? valid_available : config_.max_buffer_bytes;
        const std::string_view window(buffer_.data(), valid_available);

        // Prefer splitting on the last ASCII whitespace within max_cut.
        std::size_t split_at = 0;
        for (std::size_t i = max_cut; i > 0; --i) {
            if (is_ascii_space(window[i - 1])) {
                split_at = i;
                break;
            }
        }
        if (split_at == 0) {
            split_at = find_last_utf8_boundary(window, max_cut);
        }
        if (split_at == 0) {
            clear();
            return TranslationError{TranslationErrorCode::input_too_large,
                                    "Stream buffer limit too small for UTF-8 code point",
                                    {}};
        }
        append_if_non_empty(emitted, window.substr(0, split_at));
        buffer_.erase(0, split_at);
    }

    return emitted;
}

Result<std::vector<std::string>> SentenceBuffer::finish() {
    if (!utf8_.finish()) {
        clear();
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Truncated UTF-8 sequence at end of stream", {}};
    }
    std::vector<std::string> emitted;
    if (!buffer_.empty()) {
        const auto boundaries = segmenter_->find_boundaries(buffer_);
        std::size_t consumed = 0;
        for (std::size_t boundary : boundaries) {
            if (boundary > consumed && boundary <= buffer_.size()) {
                append_if_non_empty(
                    emitted, std::string_view(buffer_).substr(consumed, boundary - consumed));
                consumed = boundary;
            }
        }
        if (consumed < buffer_.size()) {
            append_if_non_empty(emitted, std::string_view(buffer_).substr(consumed));
        }
    }
    clear();
    return emitted;
}

void SentenceBuffer::clear() noexcept {
    buffer_.clear();
    utf8_.reset();
}

}  // namespace breezly_translate
