package com.breezly.translate.mlkit

import android.os.Looper
import com.google.android.gms.tasks.Tasks
import com.google.mlkit.common.model.DownloadConditions
import com.google.mlkit.common.model.RemoteModelManager
import com.google.mlkit.nl.translate.TranslateLanguage
import com.google.mlkit.nl.translate.TranslateRemoteModel
import com.google.mlkit.nl.translate.Translation
import com.google.mlkit.nl.translate.Translator
import com.google.mlkit.nl.translate.TranslatorOptions
import java.io.Closeable
import java.util.Collections
import java.util.HashMap
import java.util.LinkedHashMap
import java.util.Locale
import java.util.concurrent.TimeUnit

/**
 * Reference Kotlin backend for Breezly's `make_android_mlkit_bridge()` JNI adapter.
 *
 * Requirements:
 * - Add `implementation("com.google.mlkit:translate:17.0.3")` to your Android Gradle module.
 * - Keep this class and its 5 JNI entry points in ProGuard/R8 (see `docs/MLKIT.md`).
 * - Always invoke Breezly translation/download calls from a background thread (never the main UI
 *   thread). Blocking calls on the Android main thread fail fast instead of causing an ANR.
 */
class BreezlyMlKitBridge(
    maxCachedTranslators: Int = 4,
    downloadTimeoutSeconds: Long = 180L,
    translateTimeoutSeconds: Long = 30L,
) : Closeable {

    companion object {
        // Matches MlKitCBridgeVtable::model_status integer contract in Breezly::MlKit.
        const val STATUS_DOWNLOADED = 0
        const val STATUS_NOT_DOWNLOADED = 1
        const val STATUS_DOWNLOADING = 2
        const val STATUS_UNAVAILABLE = 3
        const val STATUS_ERROR = -1
    }

    private class CachedTranslator(val src: String, val dst: String, val client: Translator) {
        var inFlight: Int = 0
        var retired: Boolean = false
    }

    private val modelManager: RemoteModelManager = RemoteModelManager.getInstance()
    private val stateLock = Any()
    // Per-language active download, in-flight translation, and deletion guards under stateLock.
    private val activeDownloads: MutableMap<String, Int> = HashMap()
    private val inFlightPerLang: MutableMap<String, Int> = HashMap()
    private val deletingLanguages: MutableSet<String> = HashSet()
    private val cacheCapacity = maxCachedTranslators.coerceAtLeast(1)
    private val downloadTimeoutSec = downloadTimeoutSeconds.coerceAtLeast(1L)
    private val translateTimeoutSec = translateTimeoutSeconds.coerceAtLeast(1L)

    // Bounded LRU cache of ML Kit Translator clients. Evicted clients are marked retired and
    // closed outside stateLock once all in-flight operations using them complete.
    private val translatorCache = LinkedHashMap<String, CachedTranslator>(cacheCapacity + 1, 0.75f, true)

    @Volatile
    private var closed = false

    private fun safeClose(client: Translator) {
        try {
            client.close()
        } catch (_: Exception) {
            // Best-effort cleanup.
        }
    }

    /**
     * Resolves a Breezly BCP-47 language tag (e.g. "en", "pl", "en-US", "zh-Hans") to a Google ML
     * Kit TranslateLanguage constant. Strips region subtags (2-letter / 3-digit) and maps
     * "zh-Hans" to Simplified Chinese ("zh"), without silently downgrading distinct 4-letter
     * scripts such as "zh-Hant".
     */
    private fun resolveLanguage(tag: String): String? {
        if (tag.isEmpty()) return null
        TranslateLanguage.fromLanguageTag(tag)?.let { return it }
        val lower = tag.lowercase(Locale.ROOT)
        if (lower != tag) {
            TranslateLanguage.fromLanguageTag(lower)?.let { return it }
        }
        if (lower == "zh-hans" || lower.startsWith("zh-hans-")) {
            return TranslateLanguage.CHINESE
        }
        val parts = lower.split('-')
        if (parts.size >= 2 && (parts[1].length == 2 || parts[1].length == 3)) {
            return TranslateLanguage.fromLanguageTag(parts[0])
        }
        return null
    }

    private fun adjustInFlightLocked(lang: String, delta: Int) {
        val next = (inFlightPerLang[lang] ?: 0) + delta
        if (next <= 0) {
            inFlightPerLang.remove(lang)
        } else {
            inFlightPerLang[lang] = next
        }
    }

    private fun isMainThread(): Boolean {
        val mainLooper = Looper.getMainLooper() ?: return false
        return mainLooper.thread === Thread.currentThread()
    }

    private fun isLanguageDownloaded(mlkitLang: String): Boolean {
        // English is bundled/built-in with ML Kit Translate and does not require a remote model.
        if (mlkitLang == TranslateLanguage.ENGLISH) {
            return true
        }
        val remoteModel = TranslateRemoteModel.Builder(mlkitLang).build()
        return Tasks.await(
            modelManager.isModelDownloaded(remoteModel),
            translateTimeoutSec,
            TimeUnit.SECONDS,
        )
    }

    private fun acquireTranslator(src: String, dst: String): CachedTranslator? {
        val key = "$src->$dst"
        var evictedToClose: Translator? = null
        val acquired: CachedTranslator? = synchronized(stateLock) {
            if (closed || deletingLanguages.contains(src) || deletingLanguages.contains(dst)) {
                return@synchronized null
            }
            val existing = translatorCache[key]
            if (existing != null) {
                existing.inFlight += 1
                adjustInFlightLocked(src, +1)
                adjustInFlightLocked(dst, +1)
                return@synchronized existing
            }
            val options = TranslatorOptions.Builder()
                .setSourceLanguage(src)
                .setTargetLanguage(dst)
                .build()
            val entry = CachedTranslator(src, dst, Translation.getClient(options))
            entry.inFlight = 1
            adjustInFlightLocked(src, +1)
            adjustInFlightLocked(dst, +1)
            translatorCache[key] = entry
            if (translatorCache.size > cacheCapacity) {
                val eldestIt = translatorCache.entries.iterator()
                if (eldestIt.hasNext()) {
                    val eldest = eldestIt.next().value
                    eldestIt.remove()
                    eldest.retired = true
                    if (eldest.inFlight == 0) {
                        evictedToClose = eldest.client
                    }
                }
            }
            entry
        }
        evictedToClose?.let { safeClose(it) }
        return acquired
    }

    private fun releaseTranslator(entry: CachedTranslator) {
        var shouldClose = false
        synchronized(stateLock) {
            entry.inFlight -= 1
            adjustInFlightLocked(entry.src, -1)
            adjustInFlightLocked(entry.dst, -1)
            if (entry.inFlight <= 0 && entry.retired) {
                shouldClose = true
            }
        }
        if (shouldClose) {
            safeClose(entry.client)
        }
    }

    private fun markLanguageDownloadDeltaLocked(lang: String, delta: Int) {
        if (lang == TranslateLanguage.ENGLISH) return
        val next = (activeDownloads[lang] ?: 0) + delta
        if (next <= 0) {
            activeDownloads.remove(lang)
        } else {
            activeDownloads[lang] = next
        }
    }

    /** Called via JNI: `(Ljava/lang/String;)Z` */
    fun supportsLanguage(langCode: String): Boolean {
        return !closed && resolveLanguage(langCode) != null
    }

    /** Called via JNI: `(Ljava/lang/String;Ljava/lang/String;)I` */
    fun modelStatus(sourceLang: String, targetLang: String): Int {
        if (closed) return STATUS_ERROR
        val src = resolveLanguage(sourceLang) ?: return STATUS_UNAVAILABLE
        val dst = resolveLanguage(targetLang) ?: return STATUS_UNAVAILABLE
        if (src == dst) return STATUS_UNAVAILABLE
        if (isMainThread()) {
            return STATUS_ERROR
        }
        return try {
            val srcReady = isLanguageDownloaded(src)
            val dstReady = isLanguageDownloaded(dst)
            if (srcReady && dstReady) {
                return STATUS_DOWNLOADED
            }
            synchronized(stateLock) {
                val srcBusy = !srcReady && (activeDownloads[src] ?: 0) > 0
                val dstBusy = !dstReady && (activeDownloads[dst] ?: 0) > 0
                if (srcBusy || dstBusy) STATUS_DOWNLOADING else STATUS_NOT_DOWNLOADED
            }
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            STATUS_ERROR
        } catch (_: Exception) {
            STATUS_ERROR
        }
    }

    /** Called via JNI: `(Ljava/lang/String;Ljava/lang/String;Z)I` */
    fun ensureDownloaded(sourceLang: String, targetLang: String, requireWifi: Boolean): Int {
        if (closed || isMainThread()) return STATUS_ERROR
        val src = resolveLanguage(sourceLang) ?: return STATUS_ERROR
        val dst = resolveLanguage(targetLang) ?: return STATUS_ERROR
        if (src == dst) return STATUS_ERROR
        val entry = acquireTranslator(src, dst) ?: return STATUS_ERROR

        val conditionsBuilder = DownloadConditions.Builder()
        if (requireWifi) {
            conditionsBuilder.requireWifi()
        }
        val conditions = conditionsBuilder.build()

        synchronized(stateLock) {
            markLanguageDownloadDeltaLocked(src, +1)
            markLanguageDownloadDeltaLocked(dst, +1)
        }
        return try {
            Tasks.await(
                entry.client.downloadModelIfNeeded(conditions),
                downloadTimeoutSec,
                TimeUnit.SECONDS,
            )
            0
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            STATUS_ERROR
        } catch (_: Exception) {
            STATUS_ERROR
        } finally {
            synchronized(stateLock) {
                markLanguageDownloadDeltaLocked(src, -1)
                markLanguageDownloadDeltaLocked(dst, -1)
            }
            releaseTranslator(entry)
        }
    }

    /**
     * Called via JNI: `(Ljava/lang/String;Ljava/lang/String;[B)[B`
     * Uses raw UTF-8 byte arrays to guarantee lossless supplementary Unicode (emoji/CJK) handling.
     */
    fun translateUtf8(sourceLang: String, targetLang: String, utf8Input: ByteArray): ByteArray? {
        if (closed || isMainThread()) return null
        val src = resolveLanguage(sourceLang) ?: return null
        val dst = resolveLanguage(targetLang) ?: return null
        if (src == dst) return null
        val entry = acquireTranslator(src, dst) ?: return null

        val inputText = String(utf8Input, Charsets.UTF_8)
        return try {
            val translated = Tasks.await(
                entry.client.translate(inputText),
                translateTimeoutSec,
                TimeUnit.SECONDS,
            )
            translated.toByteArray(Charsets.UTF_8)
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            null
        } catch (_: Exception) {
            null
        } finally {
            releaseTranslator(entry)
        }
    }

    /** Optional app-level helper to delete an unused language model (~30 MB) to reclaim storage. */
    fun deleteDownloadedLanguage(langCode: String): Boolean {
        if (closed || isMainThread()) return false
        val mlkitLang = resolveLanguage(langCode) ?: return false
        if (mlkitLang == TranslateLanguage.ENGLISH) return false

        val toClose = ArrayList<Translator>()
        synchronized(stateLock) {
            if ((activeDownloads[mlkitLang] ?: 0) > 0 ||
                (inFlightPerLang[mlkitLang] ?: 0) > 0 ||
                deletingLanguages.contains(mlkitLang)
            ) {
                return false
            }
            deletingLanguages.add(mlkitLang)
            val it = translatorCache.entries.iterator()
            while (it.hasNext()) {
                val entry = it.next().value
                if (entry.src == mlkitLang || entry.dst == mlkitLang) {
                    it.remove()
                    entry.retired = true
                    if (entry.inFlight == 0) {
                        toClose.add(entry.client)
                    }
                }
            }
        }
        return try {
            for (client in toClose) {
                safeClose(client)
            }
            val remoteModel = TranslateRemoteModel.Builder(mlkitLang).build()
            Tasks.await(
                modelManager.deleteDownloadedModel(remoteModel),
                translateTimeoutSec,
                TimeUnit.SECONDS,
            )
            true
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            false
        } catch (_: Exception) {
            false
        } finally {
            synchronized(stateLock) {
                deletingLanguages.remove(mlkitLang)
            }
        }
    }

    /** Optional app-level helper returning the set of currently downloaded language tags. */
    fun listDownloadedLanguages(): Set<String> {
        if (closed || isMainThread()) return Collections.emptySet()
        return try {
            val models = Tasks.await(
                modelManager.getDownloadedModels(TranslateRemoteModel::class.java),
                translateTimeoutSec,
                TimeUnit.SECONDS,
            )
            models.mapTo(LinkedHashSet()) { it.language }
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            Collections.emptySet()
        } catch (_: Exception) {
            Collections.emptySet()
        }
    }

    /** Called via JNI on bridge destruction: `()V` */
    override fun close() {
        val toClose = ArrayList<Translator>()
        synchronized(stateLock) {
            if (closed) return
            closed = true
            for (entry in translatorCache.values) {
                entry.retired = true
                if (entry.inFlight == 0) {
                    toClose.add(entry.client)
                }
            }
            translatorCache.clear()
        }
        for (client in toClose) {
            safeClose(client)
        }
    }
}
