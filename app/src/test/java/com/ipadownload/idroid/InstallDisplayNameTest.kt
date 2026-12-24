package com.ipadownload.idroid

import org.junit.Assert.assertEquals
import org.junit.Test

class InstallDisplayNameTest {
    @Test
    fun usesAppNameInsteadOfStoredFilename() {
        assertEquals("微信.ipa", installDisplayName("微信", "123.decrypted.ipa"))
        assertEquals("App / Game.ipa", installDisplayName(" App / Game ", "123.ipa"))
    }

    @Test
    fun handlesBlankNamesAndControlCharacters() {
        assertEquals("123.decrypted.ipa", installDisplayName(" \n ", "123.decrypted.ipa"))
        assertEquals("App Name.ipa", installDisplayName("App\nName", "123.ipa"))
    }
}
