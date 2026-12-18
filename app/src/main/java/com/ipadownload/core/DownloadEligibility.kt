package com.ipadownload.core

/**
 * Pure pre-download eligibility check used across Discover, Search, Developer, and Detail screens
 * so users are informed immediately when an app's region doesn't match their Apple ID or when a
 * paid app must be bought in the official App Store first.
 */
sealed interface DownloadCheckResult {
    data object Allowed : DownloadCheckResult

    data class RegionMismatch(
        val appRegion: String,
        val accountRegion: String,
    ) : DownloadCheckResult

    data class PaidApp(
        val priceLabel: String,
    ) : DownloadCheckResult
}

object DownloadEligibility {
    fun isRegionMismatch(accountCountry: String?, browsingCountry: String?): Boolean {
        val account = accountCountry?.trim()?.uppercase()?.takeIf { it.isNotEmpty() } ?: return false
        val browsing = browsingCountry?.trim()?.uppercase()?.takeIf { it.isNotEmpty() } ?: return false
        return account != browsing
    }

    fun check(
        accountCountry: String?,
        appRegion: String?,
        isPaid: Boolean,
        priceLabel: String? = null,
    ): DownloadCheckResult {
        if (isRegionMismatch(accountCountry, appRegion)) {
            return DownloadCheckResult.RegionMismatch(
                appRegion = appRegion!!.trim().uppercase(),
                accountRegion = accountCountry!!.trim().uppercase(),
            )
        }
        if (isPaid) {
            return DownloadCheckResult.PaidApp(priceLabel = priceLabel?.trim().orEmpty())
        }
        return DownloadCheckResult.Allowed
    }
}
