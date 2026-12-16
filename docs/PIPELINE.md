# Translation Pipeline

[← Back to README](../README.md)

Every `Translator::translate()` call runs a deterministic pipeline around the active engine:

1. **Input validation:** verifies valid UTF-8 and enforces `TranslatorConfig::max_input_bytes`
   (and `ModelDescriptor::max_input_bytes` if set).
2. **Language resolution & auto-detection:** normalizes BCP-47 tags via `LanguageRegistry`
   (resolving aliases like `zh-TW` → `zh-Hant`). If `source` is `"auto"`, runs
   `ILanguageDetector` (built-in Unicode script + Latin trigram detector, or custom).
3. **Cache lookup (`TranslationCache`):** checks the thread-safe bounded LRU cache keyed by
   engine, model/version, normalized pair, input text, and active options (including glossary
   fingerprint). Hits return immediately with `result.from_cache == true`.
4. **Text protection:**
   - **Placeholder protection** masks braced variables (`{hero}`, `{{count}}`), printf/format
     identifiers (`%s`, `%1$d`), URLs, HTML tags, and inline code spans before inference.
   - **Glossary** matches terms in linear time using an Aho-Corasick / Trie matcher (longest match
     first, optional `case_sensitive` and `match_whole_word`) and replaces them with collision-safe
     sentinel tokens.
5. **Model acquisition & inference:** acquires a `ModelLease` from `IModelProvider`, invokes
   `ITranslationModel::translate()`, and releases the lease immediately on return or error.
6. **Restoration & validation:** restores glossary targets and original placeholders, verifies that
   the engine did not drop or corrupt tokens (`TranslationErrorCode::placeholder_corrupted`),
   checks `max_output_bytes`, and stores successful results in the cache.

## Sessions (`TranslationSession`)

Use `Translator::create_session(pair, options)` when translating many lines with the same language
pair, glossary, and placeholder rules:

```cpp
auto session = translator.create_session({"en", "pl"}, opts).value();
auto r1 = session.translate("Welcome, {hero}!");
auto r2 = session.translate("Your HP is full.");
```

- Snapshots normalized languages and glossary rules once at creation time.
- Does **not** pin a model in memory; models may be unloaded and reloaded transparently between
  calls.

## Streaming (`TranslationStream`)

Use `Translator::create_stream()` or `TranslationSession::create_stream()` for incremental text
(subtitles, chat logs, LLM output):

```cpp
auto stream = session.create_stream().value();
auto segs1 = stream.push("Hello {hero}! How are ");
auto segs2 = stream.push("you doing today?");
auto tail  = stream.finish();
```

- `SentenceBuffer` segments incoming UTF-8 chunks across sentence boundaries (handling decimal
  numbers, common abbreviations, CJK punctuation, and UTF-8 codepoint boundaries) up to
  `StreamOptions::max_buffer_bytes`.
- Calling `stream.cancel()` or triggering `std::stop_token` transitions the stream cleanly to
  `cancelled`.
