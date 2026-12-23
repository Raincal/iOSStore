package com.ipadownload.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/** Small user preferences, observable from Compose. */
class Settings(context: Context) {
    private val prefs = context.getSharedPreferences("settings", Context.MODE_PRIVATE)

    private val _country = MutableStateFlow(prefs.getString(KEY_COUNTRY, null) ?: "CN")
    val country: StateFlow<String> = _country.asStateFlow()

    private val _autoDecrypt = MutableStateFlow(prefs.getBoolean(KEY_AUTO_DECRYPT, true))
    val autoDecrypt: StateFlow<Boolean> = _autoDecrypt.asStateFlow()

    private val _autoInstall = MutableStateFlow(prefs.getBoolean(KEY_AUTO_INSTALL, false))
    val autoInstall: StateFlow<Boolean> = _autoInstall.asStateFlow()

    private val _autoLicense = MutableStateFlow(prefs.getBoolean(KEY_AUTO_LICENSE, true))
    val autoLicense: StateFlow<Boolean> = _autoLicense.asStateFlow()

    private val _maxConcurrentDownloads = MutableStateFlow(
        prefs.getInt(KEY_MAX_CONCURRENT_DOWNLOADS, DEFAULT_CONCURRENT_DOWNLOADS)
            .coerceIn(MIN_CONCURRENT_DOWNLOADS, MAX_CONCURRENT_DOWNLOADS),
    )
    val maxConcurrentDownloads: StateFlow<Int> = _maxConcurrentDownloads.asStateFlow()

    /** Version of the environment that last completed a full (signer-verified) preparation. */
    var preparedVersion: Int
        get() = prefs.getInt(KEY_PREPARED, 0)
        set(value) = prefs.edit().putInt(KEY_PREPARED, value).apply()

    /** Whether the browsing country was chosen explicitly (not followed from the account). */
    var countryPinned: Boolean
        get() = prefs.getBoolean(KEY_COUNTRY_PINNED, false)
        private set(value) = prefs.edit().putBoolean(KEY_COUNTRY_PINNED, value).apply()

    fun setCountry(code: String, explicit: Boolean = true) {
        _country.value = code.uppercase()
        prefs.edit().putString(KEY_COUNTRY, code.uppercase()).apply()
        if (explicit) countryPinned = true
    }

    /** After sign-in, browse the account's storefront unless the user chose another. */
    fun followAccountCountry(code: String?) {
        if (code != null && !countryPinned && Countries.isSupported(code)) setCountry(code, explicit = false)
    }

    fun setAutoDecrypt(enabled: Boolean) {
        _autoDecrypt.value = enabled
        prefs.edit().putBoolean(KEY_AUTO_DECRYPT, enabled).apply()
    }

    fun setAutoInstall(enabled: Boolean) {
        _autoInstall.value = enabled
        prefs.edit().putBoolean(KEY_AUTO_INSTALL, enabled).apply()
    }

    fun setAutoLicense(enabled: Boolean) {
        _autoLicense.value = enabled
        prefs.edit().putBoolean(KEY_AUTO_LICENSE, enabled).apply()
    }

    fun setMaxConcurrentDownloads(count: Int) {
        val clamped = count.coerceIn(MIN_CONCURRENT_DOWNLOADS, MAX_CONCURRENT_DOWNLOADS)
        _maxConcurrentDownloads.value = clamped
        prefs.edit().putInt(KEY_MAX_CONCURRENT_DOWNLOADS, clamped).apply()
    }

    companion object {
        /** Bump when the native environment's requirements change. */
        const val ENVIRONMENT_VERSION = 2
        const val MIN_CONCURRENT_DOWNLOADS = 1
        const val DEFAULT_CONCURRENT_DOWNLOADS = 3
        const val MAX_CONCURRENT_DOWNLOADS = 5
        private const val KEY_COUNTRY = "country"
        private const val KEY_COUNTRY_PINNED = "country_pinned"
        private const val KEY_AUTO_DECRYPT = "auto_decrypt"
        private const val KEY_AUTO_INSTALL = "auto_install"
        private const val KEY_AUTO_LICENSE = "auto_license"
        private const val KEY_MAX_CONCURRENT_DOWNLOADS = "max_concurrent_downloads"
        private const val KEY_PREPARED = "prepared_version"
    }
}
