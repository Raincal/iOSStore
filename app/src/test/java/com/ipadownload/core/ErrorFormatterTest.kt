package com.ipadownload.core

import com.ipadownload.R
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ErrorFormatterTest {
    private val fakeStrings: (Int, Array<out Any>) -> String = { resId, args ->
        when (resId) {
            R.string.err_title_missing_sinf -> "Missing FairPlay license (SINF)"
            R.string.err_msg_missing_sinf -> "Re-download to fetch a licensed IPA."
            R.string.err_title_decrypt_generic -> "Decryption failed"
            R.string.err_msg_decrypt_generic -> "Could not decrypt IPA."
            R.string.err_title_generic -> "Download failed"
            R.string.err_msg_generic -> "Operation failed."
            R.string.err_msg_store -> "Apple returned: ${args.firstOrNull()}"
            else -> "res:$resId"
        }
    }

    @Test
    fun extractsRegionFromDetailAndTitle() {
        assertEquals(
            "US",
            ErrorFormatter.extractRegionCode(
                title = "Operation could not complete",
                detail = "application unavailable in account region US: App Store download metadata failed: App Not Available",
            ),
        )
        assertEquals(
            "CN",
            ErrorFormatter.extractRegionCode(
                title = "Application unavailable in CN",
                detail = "",
            ),
        )
        assertNull(ErrorFormatter.extractRegionCode("Download failed", "network timeout"))
    }

    @Test
    fun extractsAndSanitizesStoreReasons() {
        assertEquals(
            "App Not Available",
            ErrorFormatter.extractStoreReason("App Store download metadata failed: App Not Available"),
        )
        assertEquals(
            "Your Apple ID has been disabled.",
            ErrorFormatter.extractStoreReason("Apple purchase failed: Your Apple ID has been disabled."),
        )
        assertNull(
            ErrorFormatter.sanitizeTechnicalDetail("https://buy.itunes.apple.com/wa?token=secret"),
        )
    }

    @Test
    fun formatsMissingSinfDecryptErrorWithoutDownloadFailedOrApplePrefix() {
        val formatted = ErrorFormatter.classifyWithStrings(
            getString = fakeStrings,
            kind = "Unexpected",
            title = "Operation could not complete",
            message = "Private protocol responses are not included.",
            detail = "SINF manifest source is missing",
            accountCountry = null,
            isDecrypt = true,
        )
        assertEquals("Missing FairPlay license (SINF)", formatted.headline)
        assertEquals("Re-download to fetch a licensed IPA.", formatted.reason)
        assertTrue(ErrorFormatter.isMissingSinfMessage(formatted.summary))
    }

    @Test
    fun formatsGenericDecryptFallbackWithoutDownloadFailedOrApplePrefix() {
        val formatted = ErrorFormatter.classifyWithStrings(
            getString = fakeStrings,
            kind = "Unexpected",
            title = "Operation could not complete",
            message = "Private protocol responses are not included.",
            detail = "unexpected Mach-O segment alignment",
            accountCountry = null,
            isDecrypt = true,
        )
        assertEquals("Decryption failed", formatted.headline)
        assertEquals("unexpected Mach-O segment alignment", formatted.reason)
        assertFalse(formatted.summary.contains("Download failed"))
        assertFalse(formatted.summary.contains("Apple returned:"))
    }
}
