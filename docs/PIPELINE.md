# Translation Pipeline

[← Back to README](../README.md)

Every `Translator::translate()` call runs a deterministic pipeline around the active engine:

1. **Input validation:** verifies `TranslatorConfig::max_input_bytes` before allocating a copy,
   checks valid UTF-8, and validates `ModelDescriptor::max_input_bytes` if set.
2. **Language resolution & auto-detection:** normalizes BCP-47 tags via `LanguageRegistry`
   (resolving aliases like `zh-TW` → `zh-Hant`). If `source` is `"auto"`, runs
   `ILanguageDetector` (built-in Unicode script + Latin trigram heuristic detector or a custom
   implementation). When `placeholder_protection` is enabled, protected markup (HTML tags, URLs,
   identifiers, inline code) is stripped from the temporary detection sample so it does not bias
   language detection. Unsupported languages sharing a script (such as Bulgarian/Serbian Cyrillic,
   Persian/Urdu Arabic, or Marathi/Nepali Devanagari), unsupported scripts, and regional variant
   ties (`en-US` vs `en-GB`) are calibrated to report `is_reliable = false`.
3. **Text protection:**
   - **Placeholder protection** masks braced variables (`{hero}`, `{0}`, `{count:d}`, `{{count}}`),
     printf specifiers (`%s`, `%1$d`, `%02x`, `%.2f`), uppercase/underscored IDs (`NPC_001`),
     URLs (respecting CJK/Unicode delimiters and IPv6 brackets), HTML tags, inline code spans, and
     Trie-indexed `custom_literals` in linear time before inference.
   - **Glossary** matches terms in linear time using a folded-Unicode Trie matcher (longest match
     first, case-sensitive priority, optional `match_whole_word` with Unicode script boundary
     awareness) while skipping generated placeholder tokens via a byte Trie.
4. **Cache lookup (`TranslationCache`):** checks the thread-safe bounded LRU cache keyed by
   engine, model/version, normalized pair, `prepared_text`, and active placeholder/glossary token
   signature (so inputs differing only in masked placeholder values share cached translations while
   distinct masking configurations stay isolated). Hits return immediately with
   `result.from_cache == true` before restoration.
5. **Model acquisition & inference:** acquires a `ModelLease` from `IModelProvider`, invokes
   `ITranslationModel::translate()`, and releases the lease immediately on return or error.
6. **Restoration & validation:** restores glossary targets and original placeholders in a single
   pass, verifies that the engine did not drop or duplicate tokens
   (`TranslationErrorCode::placeholder_corrupted`), checks `max_output_bytes`, and stores
   successful results in the cache (best-effort).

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
  numbers, common abbreviations, Unicode lowercase after ellipsis, grouped CJK terminators such as
  `！！` and `！？`, closing quotes including `」`, `»`, and `》`, and UTF-8 codepoint boundaries)
  up to `StreamOptions::max_buffer_bytes`. To keep closing quotes attached across chunk boundaries,
  a trailing CJK sentence terminator at the very end of a chunk is held until the next byte arrives
  or `finish()` is called.
- Calling `stream.cancel()` or triggering `std::stop_token` transitions the stream cleanly to
  `cancelled`.
