package com.ipadownload.data

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import okhttp3.Cache
import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.File
import java.io.IOException
import java.util.concurrent.TimeUnit

/**
 * Apple's public, account-free App Store endpoints:
 *  - iTunes Search API (keyword / developer search),
 *  - iTunes Lookup API (by app ID, bundle ID, developer ID; batched),
 *  - legacy RSS charts (free / paid / grossing / new, iPhone & iPad, per genre),
 *  - RSS customer reviews.
 *
 * Responses are cached twice: an in-memory TTL cache so re-opening a list is instant
 * (no network, no re-parse), and an OkHttp disk cache so a cold relaunch reuses Apple's
 * responses for a few minutes. Only successful results are cached; errors are never stored.
 */
class AppStoreApi(private val client: OkHttpClient = defaultClient()) {
    constructor(context: Context) : this(defaultClient(File(context.cacheDir, "appstore-http")))

    private val json = Json { ignoreUnknownKeys = true; coerceInputValues = true; explicitNulls = false }
    private val cache = MemoryCache(maxEntries = 96, ttlMillis = TimeUnit.MINUTES.toMillis(10))

    suspend fun search(
        term: String,
        country: String,
        device: Device = Device.iPhone,
        attribute: SearchAttribute = SearchAttribute.Any,
        limit: Int = 50,
    ): List<StoreApp> = cache.getOrPut("search|${country.lowercase()}|${device.searchEntity}|${attribute.value}|$limit|${term.trim().lowercase()}") {
        val url = "https://itunes.apple.com/search".toHttpUrl().newBuilder()
            .addQueryParameter("term", term)
            .addQueryParameter("country", country.lowercase())
            .addQueryParameter("media", "software")
            .addQueryParameter("entity", device.searchEntity)
            .addQueryParameter("limit", limit.coerceIn(1, 200).toString())
            .apply { attribute.value?.let { addQueryParameter("attribute", it) } }
            .build()
        results(url)
    }

    suspend fun lookup(id: Long, country: String): StoreApp? = lookupIds(listOf(id), country).firstOrNull()

    suspend fun lookupBundle(bundleId: String, country: String): StoreApp? =
        cache.getOrPut("bundle|${country.lowercase()}|$bundleId") {
            results(lookupUrl(country).addQueryParameter("bundleId", bundleId).build()).firstOrNull()
        }

    /** Batched lookup (Apple accepts comma-separated IDs; 150 per request keeps URLs short). */
    suspend fun lookupIds(ids: List<Long>, country: String, refresh: Boolean = false): List<StoreApp> {
        if (ids.isEmpty()) return emptyList()
        val wanted = ids.distinct()
        val region = country.lowercase()
        // Serve whatever is already cached per-id; only fetch the misses.
        val cached = HashMap<Long, StoreApp>()
        val missing = ArrayList<Long>()
        for (id in wanted) {
            val hit = if (refresh) null else cache.peek<StoreApp>("app|$region|$id")
            if (hit != null) cached[id] = hit.value else missing.add(id)
        }
        if (missing.isNotEmpty()) {
            missing.chunked(150).forEach { chunk ->
                val fetched = results(lookupUrl(country).addQueryParameter("id", chunk.joinToString(",")).build())
                fetched.forEach { app ->
                    cached[app.trackId] = app
                    cache.put("app|$region|${app.trackId}", app)
                }
            }
        }
        // Preserve the caller's order.
        return wanted.mapNotNull { cached[it] }
    }

    /** Every app published by a developer (artist) ID. */
    suspend fun developerApps(artistId: Long, country: String): List<StoreApp> =
        cache.getOrPut("developer|${country.lowercase()}|$artistId") {
            val url = lookupUrl(country)
                .addQueryParameter("id", artistId.toString())
                .addQueryParameter("entity", "software")
                .addQueryParameter("limit", "200")
                .build()
            results(url)
        }

    suspend fun chart(type: ChartType, country: String, genre: Int, limit: Int = 100, refresh: Boolean = false): List<ChartEntry> =
        cache.getOrPut("chart|${country.lowercase()}|${type.feed}|$genre|$limit", refresh) {
            val genrePath = if (genre == Genres.all.id) "" else "/genre=$genre"
            val url = "https://itunes.apple.com/${country.lowercase()}/rss/${type.feed}/limit=${limit.coerceIn(1, 100)}$genrePath/json"
            val root = get(url.toHttpUrl()).jsonObject
            val feed = root["feed"]?.jsonObject ?: return@getOrPut emptyList<ChartEntry>()
            entries(feed).mapIndexedNotNull { index, entry -> parseChartEntry(index + 1, entry) }
        }

    /** Chart with each entry enriched by one batched Lookup (version, size, rating, ...). */
    suspend fun chartWithDetails(type: ChartType, country: String, genre: Int, limit: Int = 100, refresh: Boolean = false): List<ChartEntry> {
        val entries = chart(type, country, genre, limit, refresh)
        val details = runCatching { lookupIds(entries.map { it.id }, country, refresh) }.getOrDefault(emptyList())
            .associateBy { it.trackId }
        return entries.map { entry -> entry.copy(details = details[entry.id]) }
    }

    suspend fun reviews(appId: Long, country: String, page: Int, sort: ReviewSort): List<Review> =
        cache.getOrPut("reviews|${country.lowercase()}|$appId|$page|${sort.path}") {
            val url = "https://itunes.apple.com/${country.lowercase()}/rss/customerreviews/page=${page.coerceIn(1, 10)}/id=$appId/sortby=${sort.path}/json"
            val feed = get(url.toHttpUrl()).jsonObject["feed"]?.jsonObject ?: return@getOrPut emptyList<Review>()
            entries(feed).mapNotNull { entry ->
                val rating = entry.label("im:rating")?.toIntOrNull() ?: return@mapNotNull null
                Review(
                    id = entry.label("id").orEmpty(),
                    author = entry["author"]?.jsonObject?.label("name").orEmpty(),
                    rating = rating,
                    title = entry.label("title").orEmpty(),
                    content = entry.label("content").orEmpty(),
                    version = entry.label("im:version").orEmpty(),
                    updated = entry.label("updated").orEmpty(),
                    votes = entry.label("im:voteCount")?.toIntOrNull() ?: 0,
                )
            }
        }

    /** Drop every cached result (used by an explicit pull-to-refresh / 刷新). */
    suspend fun invalidate() = cache.clear()

    // --- parsing -------------------------------------------------------------

    private fun lookupUrl(country: String): HttpUrl.Builder =
        "https://itunes.apple.com/lookup".toHttpUrl().newBuilder()
            .addQueryParameter("country", country.lowercase())

    private suspend fun results(url: HttpUrl): List<StoreApp> {
        val root = get(url).jsonObject
        val results = root["results"] as? JsonArray ?: return emptyList()
        return results.mapNotNull { element ->
            val obj = element as? JsonObject ?: return@mapNotNull null
            val wrapper = obj["wrapperType"]?.jsonPrimitive?.content
            if (wrapper != null && wrapper != "software") return@mapNotNull null
            runCatching { json.decodeFromJsonElement(StoreApp.serializer(), obj) }.getOrNull()
        }
    }

    /** RSS feeds return a bare object instead of an array when there is one entry. */
    private fun entries(feed: JsonObject): List<JsonObject> = when (val entry = feed["entry"]) {
        is JsonArray -> entry.mapNotNull { it as? JsonObject }
        is JsonObject -> listOf(entry)
        else -> emptyList()
    }

    private fun JsonObject.label(name: String): String? =
        (this[name] as? JsonObject)?.get("label")?.jsonPrimitive?.content

    private fun JsonObject.attribute(name: String, attribute: String): String? =
        ((this[name] as? JsonObject)?.get("attributes") as? JsonObject)?.get(attribute)?.jsonPrimitive?.content

    private fun parseChartEntry(rank: Int, entry: JsonObject): ChartEntry? {
        val id = entry.attribute("id", "im:id")?.toLongOrNull() ?: return null
        val images = (entry["im:image"] as? JsonArray)?.mapNotNull {
            (it as? JsonObject)?.get("label")?.jsonPrimitive?.content
        }
        val icon = images?.lastOrNull()?.replace(Regex("/\\d+x\\d+bb\\."), "/256x256bb.")
        val amount = entry.attribute("im:price", "amount")?.toDoubleOrNull()
        return ChartEntry(
            rank = rank,
            id = id,
            bundleId = entry.attribute("id", "im:bundleId").orEmpty(),
            name = entry.label("im:name").orEmpty(),
            artist = entry.label("im:artist").orEmpty(),
            icon = icon,
            price = if (amount == null || amount == 0.0) "" else entry.label("im:price").orEmpty(),
            category = entry.attribute("category", "label"),
            releaseDate = entry.attribute("im:releaseDate", "label"),
            summary = entry.label("summary"),
        )
    }

    private suspend fun get(url: HttpUrl): JsonElement = withContext(Dispatchers.IO) {
        val request = Request.Builder().url(url).header("Accept", "application/json").build()
        client.newCall(request).execute().use { response ->
            if (!response.isSuccessful) throw IOException("App Store 请求失败（HTTP ${response.code}）")
            val body = response.body?.string().orEmpty()
            if (body.isBlank()) throw IOException("App Store 返回了空响应")
            json.parseToJsonElement(body)
        }
    }

    companion object {
        fun defaultClient(cacheDir: File? = null): OkHttpClient = OkHttpClient.Builder()
            .connectTimeout(15, TimeUnit.SECONDS)
            .readTimeout(30, TimeUnit.SECONDS)
            .retryOnConnectionFailure(true)
            .apply {
                if (cacheDir != null) {
                    cache(Cache(cacheDir, 24L * 1024 * 1024))
                    // Apple sometimes replies no-cache; make browse responses disk-cacheable for a few minutes.
                    addNetworkInterceptor { chain ->
                        chain.proceed(chain.request())
                            .newBuilder()
                            .removeHeader("Pragma")
                            .header("Cache-Control", "public, max-age=300")
                            .build()
                    }
                }
            }
            .build()

        /** Extract an app ID from an apps.apple.com link ("…/id414478124?…"). */
        fun appIdFromLink(text: String): Long? =
            Regex("apps\\.apple\\.com/.*?/id(\\d+)").find(text)?.groupValues?.get(1)?.toLongOrNull()

        /** Country code from an apps.apple.com link ("https://apps.apple.com/cn/app/…"). */
        fun countryFromLink(text: String): String? =
            Regex("apps\\.apple\\.com/([a-z]{2})/").find(text)?.groupValues?.get(1)?.uppercase()
    }
}

/** A tiny thread-safe LRU cache with per-entry expiry. */
private class MemoryCache(private val maxEntries: Int, private val ttlMillis: Long) {
    class Hit<T>(val value: T)
    private class Entry(val value: Any?, val expiresAt: Long)

    // accessOrder = true → iteration starts at the least-recently-used entry.
    private val map = object : LinkedHashMap<String, Entry>(16, 0.75f, true) {}
    private val mutex = Mutex()

    /** Return a non-expired cached value, or null. T must match what was stored. */
    suspend fun <T> peek(key: String): Hit<T>? = mutex.withLock {
        val entry = map[key] ?: return null
        if (entry.expiresAt <= System.currentTimeMillis()) {
            map.remove(key)
            return null
        }
        @Suppress("UNCHECKED_CAST")
        Hit(entry.value as T)
    }

    suspend fun put(key: String, value: Any?) = mutex.withLock {
        map[key] = Entry(value, System.currentTimeMillis() + ttlMillis)
        trim()
    }

    suspend fun <T> getOrPut(key: String, refresh: Boolean = false, loader: suspend () -> T): T {
        if (!refresh) peek<T>(key)?.let { return it.value }
        val value = loader()
        put(key, value)
        return value
    }

    suspend fun clear() = mutex.withLock { map.clear() }

    private fun trim() {
        val iterator = map.entries.iterator()
        while (map.size > maxEntries && iterator.hasNext()) {
            iterator.next()
            iterator.remove()
        }
    }
}
