# Translation Pipeline

[← Back to README](../README.md)

Every `Translator::translate()` call runs a deterministic pipeline around the active engine:

1. **Input validation:** verifies `TranslatorConfig::max_input_bytes` before allocating a copy,
   checks valid UTF-8, and validates `ModelDescriptor::max_input_bytes` if set.
2. **Language resolution & auto-detection:** normalizes BCP-47 tags via `LanguageRegistry`
   (resolving aliases like `zh-TW` → `zh-Hant`). If `source` is `"auto"`, runs
   `ILanguageDetector` (built-in Unicode script + Latin trigram heuristic detector for common
   languages, or a custom implementation; note that unsupported languages sharing a non-Latin
   script such as Bulgarian/Serbian Cyrillic or Persian Arabic map to the primary script heuristic
   unless filtered via `allowed_languages` or handled by a custom detector).
3. **Text protection:**
   - **Placeholder protection** masks braced variables (`{hero}`, `{0}`, `{count:d}`, `{{count}}`),
     printf specifiers (`%s`, `%1$d`, `%02x`, `%.2f`), uppercase/underscored IDs (`NPC_001`),
     URLs, HTML tags, inline code spans, and `custom_literals` in linear time before inference.
   - **Glossary** matches terms in linear time using a folded-Unicode Trie matcher (longest match
     first, optional `case_sensitive` and `match_whole_word`) while skipping generated placeholder
     tokens verbatim.
4. **Cache lookup (`TranslationCache`):** checks the thread-safe bounded LRU cache keyed by
   engine, model/version, normalized pair, and `prepared_text` (so inputs differing only in masked
   placeholder values share cached translations). Hits return immediately with
   `result.from_cache == true` before restoration.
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
  numbers, common abbreviations, Unicode lowercase after ellipsis, CJK punctuation with chunk
  invariance, and UTF-8 codepoint boundaries) up to `StreamOptions::max_buffer_bytes`. To keep
  closing quotes (such as `」`) attached across chunk boundaries, a trailing CJK sentence
  terminator at the very end of a chunk is held until the next byte arrives or `finish()` is
  called.
- Calling `stream.cancel()` or triggering `std::stop_token` transitions the stream cleanly to
  `cancelled`.
