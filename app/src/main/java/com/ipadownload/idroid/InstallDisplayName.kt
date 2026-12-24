package com.ipadownload.idroid

internal fun installDisplayName(appName: String, fallback: String): String {
    val name = appName.map { if (it.isISOControl()) ' ' else it }.joinToString("").trim()
    return if (name.isEmpty()) fallback else "$name.ipa"
}
