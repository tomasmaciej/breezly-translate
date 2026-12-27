#include <iostream>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "breezly/translator.hpp"
#include "support/mock_engine.hpp"

using namespace breezly;
using breezly::test::MockEngine;

#define CHECK(expr)                          \
    do {                                     \
        if (!(expr)) {                       \
            throw std::runtime_error(#expr); \
        }                                    \
    } while (false)

namespace {

template <typename T>
void expect_error(const Result<T>& result, TranslationErrorCode code) {
    CHECK(!result);
    CHECK(result.error().code == code);
}

void basic_streaming() {
    auto engine = std::make_shared<MockEngine>();
    int seq = 0;
    engine->state->on_translate = [&](const auto& req, auto) -> Result<EngineTranslationResult> {
        ++seq;
        return EngineTranslationResult{"[" + std::to_string(seq) + "]" + std::string(req.text)};
    };
    Translator translator(engine);
    auto stream_res = translator.create_stream({"EN", "PL"});
    CHECK(stream_res);
    auto stream = std::move(stream_res).value();
    CHECK(stream.state() == StreamState::active);
    CHECK(stream.languages() == (LanguagePair{"en", "pl"}));

    // Token-by-token input across sentence boundaries
    auto r1 = stream.push("Hello");
    CHECK(r1 && r1.value().empty());
    auto r2 = stream.push(" world.");
    CHECK(r2 && r2.value().empty());  // Waits for trailing whitespace before splitting
    auto r3 = stream.push(" Second sentence! ");
    CHECK(r3 && r3.value().size() == 2);
    CHECK(r3.value()[0].text == "[1]Hello world.");
    CHECK(r3.value()[1].text == "[2]Second sentence!");

    auto r4 = stream.push("Final part");
    CHECK(r4 && r4.value().empty());
    auto fin = stream.finish();
    CHECK(fin && fin.value().size() == 1);
    CHECK(fin.value()[0].text == "[3]Final part");
    CHECK(stream.state() == StreamState::finished);
    CHECK(stream.buffered_bytes() == 0);
}

void abbreviations_and_decimals() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    auto stream = translator.create_stream({"en", "pl"}).value();

    auto r1 = stream.push("Dr. Smith paid 3.14 USD. Wait... really? ");
    CHECK(r1 && r1.value().size() == 2);
    CHECK(r1.value()[0].text == "Dr. Smith paid 3.14 USD.");
    CHECK(r1.value()[1].text == "Wait... really?");

    auto fin = stream.finish();
    CHECK(fin && fin.value().empty());
}

void cjk_and_paragraphs() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    auto stream = translator.create_stream({"en", "pl"}).value();

    auto r1 = stream.push("First paragraph\n\nSecond line");
    CHECK(r1 && r1.value().size() == 1);
    CHECK(r1.value()[0].text == "First paragraph");

    auto r2 = stream.push("。Next");
    CHECK(r2 && r2.value().size() == 1);
    CHECK(r2.value()[0].text == "Second line。");

    auto fin = stream.finish();
    CHECK(fin && fin.value().size() == 1);
    CHECK(fin.value()[0].text == "Next");
}

void incremental_utf8() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    auto stream = translator.create_stream({"pl", "en"}).value();

    // Split 4-byte emoji 🌍 (F0 9F 8C 8D) and 2-byte 'ć' (C4 87) across chunks
    const std::string text = "Cześć 🌍. ";
    std::vector<TranslationResult> collected;
    for (char c : text) {
        auto r = stream.push(std::string_view(&c, 1));
        CHECK(r);
        for (auto& item : r.value()) {
            collected.push_back(std::move(item));
        }
    }
    auto fin = stream.finish();
    CHECK(fin && fin.value().empty());
    CHECK(collected.size() == 1);
    CHECK(collected[0].text == "Cześć 🌍.");

    // Truncated UTF-8 at finish() must fail
    auto bad_stream = translator.create_stream({"pl", "en"}).value();
    CHECK(bad_stream.push("\xF0\x9F"));
    expect_error(bad_stream.finish(), TranslationErrorCode::invalid_utf8);
    CHECK(bad_stream.state() == StreamState::failed);

    // Invalid UTF-8 mid-stream must fail immediately
    auto bad_stream2 = translator.create_stream({"pl", "en"}).value();
    expect_error(bad_stream2.push("\xC0\xAF"), TranslationErrorCode::invalid_utf8);
    CHECK(bad_stream2.state() == StreamState::failed);
}

void buffer_limit_and_forced_split() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    auto stream = translator.create_stream({"en", "pl"}, {.max_buffer_bytes = 10}).value();

    auto r1 = stream.push("alpha beta gamma");
    CHECK(r1 && !r1.value().empty());
    CHECK(stream.buffered_bytes() <= 10);

    auto fin = stream.finish();
    CHECK(fin);
    std::string combined;
    for (const auto& item : r1.value()) {
        if (!combined.empty()) {
            combined += ' ';
        }
        combined += item.text;
    }
    for (const auto& item : fin.value()) {
        if (!combined.empty()) {
            combined += ' ';
        }
        combined += item.text;
    }
    CHECK(combined == "alpha beta gamma");

    // Buffer too small for a single 4-byte UTF-8 code point
    auto tiny = translator.create_stream({"en", "pl"}, {.max_buffer_bytes = 2}).value();
    expect_error(tiny.push("🌍"), TranslationErrorCode::input_too_large);
    CHECK(tiny.state() == StreamState::failed);
}

void state_and_cancellation() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);

    // Invalid creation options
    expect_error(translator.create_stream({"en", "pl"}, {.max_buffer_bytes = 0}),
                 TranslationErrorCode::invalid_argument);
    expect_error(translator.create_stream({"en_US", "pl"}), TranslationErrorCode::invalid_argument);

    // Explicit cancel()
    auto s1 = translator.create_stream({"en", "pl"}).value();
    CHECK(s1.push("Hello"));
    s1.cancel();
    CHECK(s1.state() == StreamState::cancelled);
    CHECK(s1.buffered_bytes() == 0);
    expect_error(s1.push(" world."), TranslationErrorCode::invalid_stream_state);
    expect_error(s1.finish(), TranslationErrorCode::invalid_stream_state);

    // Stop token cancellation during push()
    auto s2 = translator.create_stream({"en", "pl"}).value();
    std::stop_source stop;
    stop.request_stop();
    expect_error(s2.push("Hello. ", stop.get_token()), TranslationErrorCode::cancelled);
    CHECK(s2.state() == StreamState::cancelled);

    // Push after finish()
    auto s3 = translator.create_stream({"en", "pl"}).value();
    CHECK(s3.finish());
    CHECK(s3.state() == StreamState::finished);
    expect_error(s3.push("late"), TranslationErrorCode::invalid_stream_state);
    expect_error(s3.finish(), TranslationErrorCode::invalid_stream_state);
}

void custom_segmenter() {
    class PipeSegmenter final : public ISentenceSegmenter {
       public:
        std::vector<std::size_t> find_boundaries(std::string_view text) const override {
            std::vector<std::size_t> out;
            for (std::size_t i = 0; i < text.size(); ++i) {
                if (text[i] == '|') {
                    out.push_back(i + 1);
                }
            }
            return out;
        }
    };

    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    auto stream =
        translator.create_stream({"en", "pl"}, {.segmenter = std::make_shared<PipeSegmenter>()})
            .value();

    auto r = stream.push("one|two|three");
    CHECK(r && r.value().size() == 2);
    CHECK(r.value()[0].text == "one|");
    CHECK(r.value()[1].text == "two|");

    auto fin = stream.finish();
    CHECK(fin && fin.value().size() == 1);
    CHECK(fin.value()[0].text == "three");
}

void large_unpunctuated_chunk_linear() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    auto stream = translator.create_stream({"en", "pl"}, {.max_buffer_bytes = 256}).value();

    // 256 KB unpunctuated chunk must split in linear time without O(N^2) slowdown
    std::string big;
    big.reserve(256 * 1024);
    for (int i = 0; i < 32768; ++i) {
        big.append("word123 ");
    }
    auto res = stream.push(big);
    CHECK(res && res.value().size() >= 1000);
    CHECK(stream.buffered_bytes() <= 256);
    auto fin = stream.finish();
    CHECK(fin);
}

void buggy_or_throwing_segmenter() {
    class MisalignedSegmenter final : public ISentenceSegmenter {
       public:
        std::vector<std::size_t> find_boundaries(std::string_view) const override {
            return {1};  // Splits 2-byte UTF-8 'ć' (C4 87) mid-codepoint!
        }
    };
    class ThrowingSegmenter final : public ISentenceSegmenter {
       public:
        std::vector<std::size_t> find_boundaries(std::string_view) const override {
            throw std::runtime_error("segmenter boom");
        }
    };

    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);

    auto s1 =
        translator
            .create_stream({"pl", "en"}, {.segmenter = std::make_shared<MisalignedSegmenter>()})
            .value();
    expect_error(s1.push("ć"), TranslationErrorCode::internal_error);
    CHECK(s1.state() == StreamState::failed);

    auto s2 =
        translator.create_stream({"pl", "en"}, {.segmenter = std::make_shared<ThrowingSegmenter>()})
            .value();
    expect_error(s2.push("Hello. "), TranslationErrorCode::internal_error);
    CHECK(s2.state() == StreamState::failed);
}

void quotes_ellipsis_and_cjk_closing() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);

    // Quoted sentence before lowercase word must still split ("Hi." is NOT an ellipsis)
    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r = s.push("He said \"Hi.\" next sentence. ");
        CHECK(r && r.value().size() == 2);
        CHECK(r.value()[0].text == "He said \"Hi.\"");
        CHECK(r.value()[1].text == "next sentence.");
        CHECK(s.finish());
    }

    // Streaming ellipsis invariance across chunk boundary ("Wait... " + "really?")
    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r1 = s.push("Wait... ");
        CHECK(r1 && r1.value().empty());
        auto r2 = s.push("really? Yes. ");
        CHECK(r2 && r2.value().size() == 2);
        CHECK(r2.value()[0].text == "Wait... really?");
        CHECK(r2.value()[1].text == "Yes.");
        CHECK(s.finish());
    }

    // CJK closing punctuation stays attached to sentence
    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r = s.push("こんにちは。」次の文");
        CHECK(r && r.value().size() == 1);
        CHECK(r.value()[0].text == "こんにちは。」");
        auto fin = s.finish();
        CHECK(fin && fin.value().size() == 1);
        CHECK(fin.value()[0].text == "次の文");
    }
}

void multibyte_forced_split_no_spaces() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    auto stream = translator.create_stream({"en", "pl"}, {.max_buffer_bytes = 8}).value();

    // Continuous 4-byte emojis with no spaces: 5 * 4 = 20 bytes
    const std::string emojis = "🌍🌍🌍🌍🌍";
    auto r = stream.push(emojis);
    CHECK(r && !r.value().empty());
    CHECK(stream.buffered_bytes() <= 8);
    auto fin = stream.finish();
    CHECK(fin);
    std::string combined;
    for (const auto& item : r.value()) {
        combined += item.text;
    }
    for (const auto& item : fin.value()) {
        combined += item.text;
    }
    CHECK(combined == emojis);

    // Early 2nd-byte UTF-8 rejection (overlong 0xE0 0x80 and surrogate 0xED 0xA0)
    IncrementalUtf8Validator v;
    CHECK(!v.push("\xE0\x80"));
    CHECK(v.pending_bytes() == 0);
    CHECK(!v.push("\xED\xA0"));
    CHECK(v.pending_bytes() == 0);
}

void mixed_terminator_not_ellipsis() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    auto s = translator.create_stream({"en", "pl"}).value();
    // ".?" is NOT an ellipsis; it should split even before a lowercase word.
    auto r = s.push("What.? next sentence. ");
    CHECK(r && r.value().size() == 2);
    CHECK(r.value()[0].text == "What.?");
    CHECK(r.value()[1].text == "next sentence.");
    CHECK(s.finish());
}

void unicode_ellipsis_and_cjk_chunk_invariance() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);

    {
        auto s = translator.create_stream({"pl", "en"}).value();
        auto r = s.push("Czekaj... śpisz? Tak. ");
        CHECK(r && r.value().size() == 2);
        CHECK(r.value()[0].text == "Czekaj... śpisz?");
        CHECK(r.value()[1].text == "Tak.");
        CHECK(s.finish());
    }
    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r = s.push("Подожди... правда? Да. ");
        CHECK(r && r.value().size() == 2);
        CHECK(r.value()[0].text == "Подожди... правда?");
        CHECK(r.value()[1].text == "Да.");
        CHECK(s.finish());
    }

    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r1 = s.push("こんにちは。");
        CHECK(r1 && r1.value().empty());
        auto r2 = s.push("」次の文");
        CHECK(r2 && r2.value().size() == 1);
        CHECK(r2.value()[0].text == "こんにちは。」");
        auto fin = s.finish();
        CHECK(fin && fin.value().size() == 1);
        CHECK(fin.value()[0].text == "次の文");
    }
}

void cjk_multiple_terminators() {
    // Regression for AUD-09: consecutive CJK terminators (！！, ！？) must stay grouped.
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);

    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r = s.push("「すごい！！」次の文");
        CHECK(r && r.value().size() == 1);
        CHECK(r.value()[0].text == "「すごい！！」");
        auto fin = s.finish();
        CHECK(fin && fin.value().size() == 1);
        CHECK(fin.value()[0].text == "次の文");
    }
    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r1 = s.push("本当！");
        CHECK(r1 && r1.value().empty());
        auto r2 = s.push("？はい。次");
        CHECK(r2 && r2.value().size() == 2);
        CHECK(r2.value()[0].text == "本当！？");
        CHECK(r2.value()[1].text == "はい。");
        auto fin = s.finish();
        CHECK(fin && fin.value().size() == 1);
        CHECK(fin.value()[0].text == "次");
    }
    // Medium #12: guillemet » (U+00BB) and CJK double angle bracket 》 (U+300B) stay attached
    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r = s.push("«Привет!» Как дела? ");
        CHECK(r && r.value().size() == 2);
        CHECK(r.value()[0].text == "«Привет!»");
        CHECK(r.value()[1].text == "Как дела?");
        CHECK(s.finish());
    }
    {
        auto s = translator.create_stream({"en", "pl"}).value();
        auto r = s.push("《你好！》下一句");
        CHECK(r && r.value().size() == 1);
        CHECK(r.value()[0].text == "《你好！》");
        auto fin = s.finish();
        CHECK(fin && fin.value().size() == 1);
        CHECK(fin.value()[0].text == "下一句");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"basic_streaming", basic_streaming},
        {"abbreviations_and_decimals", abbreviations_and_decimals},
        {"cjk_and_paragraphs", cjk_and_paragraphs},
        {"incremental_utf8", incremental_utf8},
        {"buffer_limit_and_forced_split", buffer_limit_and_forced_split},
        {"state_and_cancellation", state_and_cancellation},
        {"custom_segmenter", custom_segmenter},
        {"large_unpunctuated_chunk_linear", large_unpunctuated_chunk_linear},
        {"buggy_or_throwing_segmenter", buggy_or_throwing_segmenter},
        {"quotes_ellipsis_and_cjk_closing", quotes_ellipsis_and_cjk_closing},
        {"multibyte_forced_split_no_spaces", multibyte_forced_split_no_spaces},
        {"mixed_terminator_not_ellipsis", mixed_terminator_not_ellipsis},
        {"unicode_ellipsis_and_cjk_chunk_invariance", unicode_ellipsis_and_cjk_chunk_invariance},
        {"cjk_multiple_terminators", cjk_multiple_terminators},
    };
    if (argc != 2) {
        return 2;
    }
    for (const auto& [name, run] : tests) {
        if (name == argv[1]) {
            try {
                run();
                return 0;
            } catch (const std::exception& e) {
                std::cerr << name << ": " << e.what() << '\n';
                return 1;
            }
        }
    }
    return 2;
}
