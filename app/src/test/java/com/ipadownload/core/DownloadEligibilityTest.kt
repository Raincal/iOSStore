package com.ipadownload.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DownloadEligibilityTest {
    @Test
    fun detectsRegionMismatchCaseInsensitively() {
        assertTrue(DownloadEligibility.isRegionMismatch("US", "CN"))
        assertTrue(DownloadEligibility.isRegionMismatch("us", "cn"))
        assertFalse(DownloadEligibility.isRegionMismatch("US", "us"))
        assertFalse(DownloadEligibility.isRegionMismatch(null, "CN"))
        assertFalse(DownloadEligibility.isRegionMismatch("US", null))
        assertFalse(DownloadEligibility.isRegionMismatch("", "CN"))
    }

    @Test
    fun allowsFreeAppInMatchingRegion() {
        assertEquals(
            DownloadCheckResult.Allowed,
            DownloadEligibility.check(accountCountry = "US", appRegion = "us", isPaid = false, priceLabel = null),
        )
    }

    @Test
    fun flagsRegionMismatchBeforePaidApp() {
        assertEquals(
            DownloadCheckResult.RegionMismatch(appRegion = "CN", accountRegion = "US"),
            DownloadEligibility.check(accountCountry = "US", appRegion = "cn", isPaid = true, priceLabel = "¥15.00"),
        )
        assertEquals(
            DownloadCheckResult.RegionMismatch(appRegion = "JP", accountRegion = "US"),
            DownloadEligibility.check(accountCountry = "US", appRegion = "jp", isPaid = false, priceLabel = null),
        )
    }

    @Test
    fun flagsPaidAppInMatchingRegionOrWhenSignedOut() {
        assertEquals(
            DownloadCheckResult.PaidApp("$1.99"),
            DownloadEligibility.check(accountCountry = "US", appRegion = "US", isPaid = true, priceLabel = "$1.99"),
        )
        assertEquals(
            DownloadCheckResult.PaidApp("¥18.00"),
            DownloadEligibility.check(accountCountry = null, appRegion = "CN", isPaid = true, priceLabel = "¥18.00"),
        )
    }

    @Test
    fun allowsLibraryOwnedAppWhenAppRegionOmitted() {
        assertEquals(
            DownloadCheckResult.Allowed,
            DownloadEligibility.check(accountCountry = "US", appRegion = null, isPaid = false, priceLabel = null),
        )
    }
}
