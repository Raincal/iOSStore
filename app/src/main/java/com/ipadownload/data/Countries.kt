package com.ipadownload.data

import java.util.Locale

/** App Store storefronts supported by the engine (matches the native engine storefront table). */
object Countries {
    private val codes = listOf(
        "US","FR","DE","GB","AT","BE","FI","GR","IE","IT","LU","NL","PT","ES","CA","SE","NO","DK","CH","AU",
        "NZ","JP","HK","SG","CN","KR","IN","MX","RU","TW","VN","ZA","MY","PH","TH","ID","PK","PL","SA","TR",
        "AE","HU","CL","NP","PA","LK","RO","MV","CZ","BD","IL","UA","KW","HR","CR","SK","LB","QA","SI","RS",
        "CO","VE","BR","GT","AR","SV","PE","DO","EC","HN","JM","NI","PY","UY","MO","EG","KZ","EE","LV","LT",
        "MT","LI","MD","AM","BW","BG","CI","JO","KE","MK","MG","ML","MU","NE","SN","TN","UG","AI","BS","AG",
        "BB","BM","VG","KY","DM","GD","MS","KN","LC","VC","TT","TC","GY","SR","BZ","BO","CY","IS","BH","BN",
        "NG","OM","DZ","AO","BY","UZ","AZ","YE","TZ","GH","AL","MN","GE","IQ"
    )

    data class Country(val code: String, val name: String)

    /** Frequently used regions first, then the rest alphabetically by localized name. */
    val all: List<Country> by lazy {
        val pinned = listOf("CN", "US", "HK", "TW", "JP", "KR", "GB", "SG")
        val locale = Locale.getDefault()
        val countries = codes.map { Country(it, name(it, locale)) }
        countries.filter { it.code in pinned }.sortedBy { pinned.indexOf(it.code) } +
            countries.filterNot { it.code in pinned }.sortedBy { it.name }
    }

    fun name(code: String, locale: Locale = Locale.getDefault()): String =
        Locale("", code).getDisplayCountry(locale).ifBlank { code }

    fun isSupported(code: String) = code.uppercase() in codes
}
