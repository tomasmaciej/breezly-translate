#include "breezly/streaming/sentence_buffer.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace breezly {
namespace {

bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

bool is_utf8_boundary(std::string_view text, std::size_t offset) noexcept {
    if (offset == 0 || offset == text.size()) {
        return true;
    }
    if (offset > text.size()) {
        return false;
    }
    return (static_cast<unsigned char>(text[offset]) & 0xC0) != 0x80;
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
    try {
        std::vector<std::string> emitted;
        // Process incoming chunk in bounded slices so buffer_ stays O(max_buffer_bytes)
        // and repeated forced splits run in O(N) rather than O(N^2).
        const std::size_t slice_step = std::max<std::size_t>(config_.max_buffer_bytes, 64);
        std::size_t chunk_pos = 0;

        while (chunk_pos < chunk.size()) {
            const std::size_t slice_len = std::min(slice_step, chunk.size() - chunk_pos);
            const std::string_view slice = chunk.substr(chunk_pos, slice_len);
            chunk_pos += slice_len;

            // Reserve before mutating utf8_ so append() cannot throw and desynchronize
            // pending_bytes_.
            if (slice.size() > std::numeric_limits<std::size_t>::max() - buffer_.size()) {
                clear();
                return TranslationError{
                    TranslationErrorCode::input_too_large, "Stream buffer size overflow", {}};
            }
            buffer_.reserve(buffer_.size() + slice.size());
            if (!utf8_.push(slice)) {
                clear();
                return TranslationError{
                    TranslationErrorCode::invalid_utf8, "Streamed input is not valid UTF-8", {}};
            }
            buffer_.append(slice);

            const std::size_t active_len = buffered_bytes();
            const std::size_t valid_len = active_len - utf8_.pending_bytes();
            if (valid_len > 0) {
                const std::string_view valid_view(buffer_.data() + read_offset_, valid_len);
                const auto boundaries = segmenter_->find_boundaries(valid_view);
                std::size_t consumed = 0;
                for (std::size_t boundary : boundaries) {
                    if (boundary > valid_len || !is_utf8_boundary(valid_view, boundary)) {
                        clear();
                        return TranslationError{TranslationErrorCode::internal_error,
                                                "Segmenter returned an invalid UTF-8 boundary",
                                                {}};
                    }
                    if (boundary > consumed) {
                        append_if_non_empty(emitted,
                                            valid_view.substr(consumed, boundary - consumed));
                        consumed = boundary;
                    }
                }
                read_offset_ += consumed;
            }

            // Enforce bounded buffer size with UTF-8-safe forced splits.
            while (buffered_bytes() > config_.max_buffer_bytes) {
                const std::size_t valid_available = buffered_bytes() - utf8_.pending_bytes();
                if (valid_available == 0) {
                    clear();
                    return TranslationError{TranslationErrorCode::input_too_large,
                                            "Stream buffer limit too small for UTF-8 code point",
                                            {}};
                }
                const std::size_t max_cut = std::min(valid_available, config_.max_buffer_bytes);
                const std::string_view window(buffer_.data() + read_offset_, valid_available);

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
                read_offset_ += split_at;
            }

            compact();
        }

        return emitted;
    } catch (const std::bad_alloc&) {
        clear();
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Stream buffer allocation failed", {}};
    } catch (...) {
        clear();
        return TranslationError{
            TranslationErrorCode::internal_error, "Unexpected exception in sentence buffer", {}};
    }
}

Result<std::vector<std::string>> SentenceBuffer::finish() {
    if (!utf8_.finish()) {
        clear();
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Truncated UTF-8 sequence at end of stream", {}};
    }
    try {
        std::vector<std::string> emitted;
        const std::size_t active_len = buffered_bytes();
        if (active_len > 0) {
            const std::string_view active_view(buffer_.data() + read_offset_, active_len);
            const auto boundaries = segmenter_->find_boundaries(active_view);
            std::size_t consumed = 0;
            for (std::size_t boundary : boundaries) {
                if (boundary > active_len || !is_utf8_boundary(active_view, boundary)) {
                    clear();
                    return TranslationError{TranslationErrorCode::internal_error,
                                            "Segmenter returned an invalid UTF-8 boundary",
                                            {}};
                }
                if (boundary > consumed) {
                    append_if_non_empty(emitted, active_view.substr(consumed, boundary - consumed));
                    consumed = boundary;
                }
            }
            if (consumed < active_len) {
                append_if_non_empty(emitted, active_view.substr(consumed));
            }
        }
        clear();
        return emitted;
    } catch (const std::bad_alloc&) {
        clear();
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Stream buffer allocation failed", {}};
    } catch (...) {
        clear();
        return TranslationError{
            TranslationErrorCode::internal_error, "Unexpected exception in sentence buffer", {}};
    }
}

void SentenceBuffer::clear() noexcept {
    buffer_.clear();
    read_offset_ = 0;
    utf8_.reset();
}

void SentenceBuffer::compact() noexcept {
    if (read_offset_ == 0) {
        return;
    }
    if (read_offset_ >= buffer_.size()) {
        buffer_.clear();
        read_offset_ = 0;
        return;
    }
    buffer_.erase(0, read_offset_);
    read_offset_ = 0;
}

}  // namespace breezly
