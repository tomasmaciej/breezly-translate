#include "breezly_translate/text/utf8.hpp"

namespace breezly_translate {

bool is_valid_utf8(std::string_view text) noexcept {
    IncrementalUtf8Validator validator;
    return validator.push(text) && validator.finish();
}

std::size_t find_last_utf8_boundary(std::string_view text, std::size_t max_bytes) noexcept {
    if (max_bytes >= text.size()) {
        return text.size();
    }
    std::size_t pos = max_bytes;
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    return pos;
}

bool IncrementalUtf8Validator::push(std::string_view chunk) noexcept {
    for (char ch : chunk) {
        const auto byte = static_cast<unsigned char>(ch);
        if (remaining_ == 0) {
            if (byte < 0x80) {
                continue;
            }
            if (byte >= 0xC2 && byte <= 0xDF) {
                remaining_ = 1;
                pending_bytes_ = 1;
                codepoint_ = byte & 0x1F;
                minimum_ = 0x80;
            } else if (byte >= 0xE0 && byte <= 0xEF) {
                remaining_ = 2;
                pending_bytes_ = 1;
                codepoint_ = byte & 0x0F;
                minimum_ = 0x800;
            } else if (byte >= 0xF0 && byte <= 0xF4) {
                remaining_ = 3;
                pending_bytes_ = 1;
                codepoint_ = byte & 0x07;
                minimum_ = 0x10000;
            } else {
                return false;
            }
        } else {
            if ((byte & 0xC0) != 0x80) {
                return false;
            }
            codepoint_ = (codepoint_ << 6) | (byte & 0x3F);
            ++pending_bytes_;
            --remaining_;
            if (remaining_ == 0) {
                pending_bytes_ = 0;
                if (codepoint_ < minimum_ || codepoint_ > 0x10FFFF ||
                    (codepoint_ >= 0xD800 && codepoint_ <= 0xDFFF)) {
                    return false;
                }
            }
        }
    }
    return true;
}

void IncrementalUtf8Validator::reset() noexcept {
    remaining_ = 0;
    pending_bytes_ = 0;
    codepoint_ = 0;
    minimum_ = 0;
}

}  // namespace breezly_translate
