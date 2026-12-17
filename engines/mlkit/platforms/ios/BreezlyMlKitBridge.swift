import Foundation
import MLKitCommon
import MLKitTranslate

/// Swift helper for managing on-device ML Kit Translate language models alongside Breezly's
/// Objective-C++ `make_ios_mlkit_bridge()` adapter (e.g. from a SwiftUI/UIKit settings screen).
public final class BreezlyMlKitModelHelper {
    private static let supportedLanguages: Set<TranslateLanguage> = TranslateLanguage.allLanguages()
    private let modelManager = ModelManager.modelManager()

    public init() {}

    /// Resolves a BCP-47 tag (e.g. "pl", "en-US", "zh-Hans") to an ML Kit `TranslateLanguage`.
    /// Strips region subtags (2 letters / 3 digits) and maps "zh-Hans" to Simplified Chinese
    /// (`zh`), without silently downgrading distinct 4-letter scripts such as "zh-Hant".
    public static func resolveLanguage(_ tag: String) -> TranslateLanguage? {
        let trimmed = tag.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.isEmpty {
            return nil
        }
        let exact = TranslateLanguage(rawValue: trimmed)
        if supportedLanguages.contains(exact) {
            return exact
        }
        let lower = trimmed.lowercased()
        let lowerLang = TranslateLanguage(rawValue: lower)
        if supportedLanguages.contains(lowerLang) {
            return lowerLang
        }
        if lower == "zh-hans" || lower.hasPrefix("zh-hans-") {
            return supportedLanguages.contains(.chinese) ? .chinese : nil
        }
        let parts = lower.split(separator: "-")
        if parts.count >= 2 && (parts[1].count == 2 || parts[1].count == 3) {
            let base = TranslateLanguage(rawValue: String(parts[0]))
            if supportedLanguages.contains(base) {
                return base
            }
        }
        return nil
    }

    /// Returns `true` when the language model is already present locally on the device.
    /// English is built-in and always returns `true`.
    public func isLanguageDownloaded(_ tag: String) -> Bool {
        guard let lang = Self.resolveLanguage(tag) else { return false }
        if lang == .english {
            return true
        }
        let remoteModel = TranslateRemoteModel.translateRemoteModel(language: lang)
        return modelManager.isModelDownloaded(remoteModel)
    }

    /// Pre-downloads both models required for a translation pair before offline gameplay.
    public func ensurePairDownloaded(
        source: String,
        target: String,
        requireWifi: Bool = true,
        allowsBackgroundDownloading: Bool = true
    ) async throws {
        guard let src = Self.resolveLanguage(source),
              let dst = Self.resolveLanguage(target),
              src != dst else {
            throw NSError(
                domain: "com.breezly.translate.mlkit",
                code: -1,
                userInfo: [
                    NSLocalizedDescriptionKey: "Unsupported language pair: \(source)->\(target)"
                ]
            )
        }
        let options = TranslatorOptions(sourceLanguage: src, targetLanguage: dst)
        let translator = Translator.translator(options: options)
        let conditions = ModelDownloadConditions(
            allowsCellularAccess: !requireWifi,
            allowsBackgroundDownloading: allowsBackgroundDownloading
        )
        try await withCheckedThrowingContinuation {
            (continuation: CheckedContinuation<Void, Error>) in
            translator.downloadModelIfNeeded(with: conditions) { error in
                // Keep `translator` strongly retained until the completion callback fires.
                _ = translator
                if let error = error {
                    continuation.resume(throwing: error)
                } else {
                    continuation.resume(returning: ())
                }
            }
        }
    }

    /// Deletes a downloaded language model (~30 MB) to reclaim device storage.
    public func deleteDownloadedLanguage(_ tag: String) async throws {
        guard let lang = Self.resolveLanguage(tag), lang != .english else {
            return
        }
        let remoteModel = TranslateRemoteModel.translateRemoteModel(language: lang)
        try await withCheckedThrowingContinuation {
            (continuation: CheckedContinuation<Void, Error>) in
            modelManager.deleteDownloadedModel(remoteModel) { error in
                if let error = error {
                    continuation.resume(throwing: error)
                } else {
                    continuation.resume(returning: ())
                }
            }
        }
    }

    /// Lists all downloaded ML Kit translation language tags (excluding built-in English).
    public func downloadedLanguageTags() -> [String] {
        return modelManager.downloadedTranslateModels.map { $0.language.rawValue }.sorted()
    }
}
