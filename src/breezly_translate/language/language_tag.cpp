#include "breezly_translate/language/language_tag.hpp"

#include <algorithm>
#include <array>

namespace breezly_translate {
namespace {

bool alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool digit(char c) {
    return c >= '0' && c <= '9';
}
char lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c;
}
char upper(char c) {
    return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
}

TranslationError invalid_tag() {
    return {
        TranslationErrorCode::invalid_argument, "Invalid or unsupported language tag syntax", {}};
}

}  // namespace

Result<LanguageTag> normalize_language_tag(std::string_view tag) {
    std::array<std::string_view, 3> parts{};
    std::size_t count = 0;
    while (true) {
        if (count == parts.size()) {
            return invalid_tag();
        }
        const auto end = tag.find('-');
        parts[count++] = tag.substr(0, end);
        if (end == std::string_view::npos) {
            break;
        }
        tag.remove_prefix(end + 1);
    }
    const auto language = parts[0];
    if ((language.size() != 2 && language.size() != 3) ||
        !std::all_of(language.begin(), language.end(), alpha)) {
        return invalid_tag();
    }
    std::string result(language);
    std::transform(result.begin(), result.end(), result.begin(), lower);
    std::size_t index = 1;
    if (index < count && parts[index].size() == 4 &&
        std::all_of(parts[index].begin(), parts[index].end(), alpha)) {
        auto script = std::string(parts[index++]);
        std::transform(script.begin(), script.end(), script.begin(), lower);
        script[0] = upper(script[0]);
        result += '-' + script;
    }
    if (index < count) {
        auto region = std::string(parts[index++]);
        if (!((region.size() == 2 && std::all_of(region.begin(), region.end(), alpha)) ||
              (region.size() == 3 && std::all_of(region.begin(), region.end(), digit)))) {
            return invalid_tag();
        }
        std::transform(region.begin(), region.end(), region.begin(), upper);
        result += '-' + region;
    }
    if (index != count) {
        return invalid_tag();
    }
    return result;
}

}  // namespace breezly_translate
