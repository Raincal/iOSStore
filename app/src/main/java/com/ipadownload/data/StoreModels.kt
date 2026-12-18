package com.ipadownload.data

import androidx.annotation.StringRes
import com.ipadownload.R
import kotlinx.serialization.Serializable

/** An application record from the iTunes Search / Lookup API. */
@Serializable
data class StoreApp(
    val trackId: Long = 0,
    val trackName: String = "",
    val bundleId: String = "",
    val version: String = "",
    val wrapperType: String? = null,
    val kind: String? = null,
    val artistId: Long? = null,
    val artistName: String = "",
    val sellerName: String? = null,
    val sellerUrl: String? = null,
    val artworkUrl60: String? = null,
    val artworkUrl100: String? = null,
    val artworkUrl512: String? = null,
    val price: Double? = null,
    val formattedPrice: String? = null,
    val currency: String? = null,
    val averageUserRating: Double? = null,
    val userRatingCount: Long? = null,
    val averageUserRatingForCurrentVersion: Double? = null,
    val userRatingCountForCurrentVersion: Long? = null,
    val fileSizeBytes: String? = null,
    val minimumOsVersion: String? = null,
    val releaseDate: String? = null,
    val currentVersionReleaseDate: String? = null,
    val releaseNotes: String? = null,
    val description: String? = null,
    val primaryGenreName: String? = null,
    val primaryGenreId: Long? = null,
    val genres: List<String> = emptyList(),
    val screenshotUrls: List<String> = emptyList(),
    val ipadScreenshotUrls: List<String> = emptyList(),
    val supportedDevices: List<String> = emptyList(),
    val languageCodesISO2A: List<String> = emptyList(),
    val contentAdvisoryRating: String? = null,
    val trackContentRating: String? = null,
    val advisories: List<String> = emptyList(),
    val features: List<String> = emptyList(),
    val trackViewUrl: String? = null,
    val artistViewUrl: String? = null,
    val isGameCenterEnabled: Boolean? = null,
) {
    val icon: String? get() = artworkUrl512 ?: artworkUrl100 ?: artworkUrl60
    val sizeBytes: Long? get() = fileSizeBytes?.toLongOrNull()
    val isFree: Boolean get() = (price ?: 0.0) <= 0.0
    val priceLabel: String get() = formattedPrice ?: if (isFree) "" else "${price ?: ""} ${currency ?: ""}".trim()
}

/** A chart position from the RSS feeds, optionally enriched by a Lookup call. */
data class ChartEntry(
    val rank: Int,
    val id: Long,
    val bundleId: String,
    val name: String,
    val artist: String,
    val icon: String?,
    val price: String,
    val category: String?,
    val releaseDate: String?,
    val summary: String?,
    val details: StoreApp? = null,
) {
    val isPaid: Boolean get() = details?.let { !it.isFree } ?: price.isNotBlank()
    val displayPrice: String? get() = details?.priceLabel?.takeIf { !details.isFree && it.isNotBlank() } ?: price.takeIf { it.isNotBlank() }
}

data class Review(
    val id: String,
    val author: String,
    val rating: Int,
    val title: String,
    val content: String,
    val version: String,
    val updated: String,
    val votes: Int,
)

enum class ReviewSort(val path: String, @StringRes val labelRes: Int) {
    Recent("mostrecent", R.string.sort_recent),
    Helpful("mosthelpful", R.string.sort_helpful),
}

/** iTunes Search `attribute` filter for software. */
enum class SearchAttribute(val value: String?, @StringRes val labelRes: Int) {
    Any(null, R.string.attr_any),
    Developer("softwareDeveloper", R.string.attr_developer),
}
