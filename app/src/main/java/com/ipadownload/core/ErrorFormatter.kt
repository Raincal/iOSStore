package com.ipadownload.core

import android.content.Context
import com.ipadownload.R
import com.ipadownload.data.Countries
import com.ipadownload.download.DownloadTask

/**
 * Translates raw native engine failures (and persisted failed [DownloadTask] records)
 * into accurate, localized, actionable root-cause messages for users.
 */
data class UserError(
    val headline: String,
    val reason: String,
    val technicalDetail: String? = null,
    val needsSignIn: Boolean = false,
) {
    val summary: String get() = "$headline：$reason"
}

object ErrorFormatter {
    private val regionFromTitle = Regex("""unavailable in ([A-Z]{2})\b""")
    private val regionFromDetail = Regex("""account region ([A-Z]{2})\b""", RegexOption.IGNORE_CASE)
    private val storeDetailPrefix = Regex(
        """(?:App Store download metadata failed|Apple purchase failed|App Store reported):\s*(.+)""",
        RegexOption.IGNORE_CASE,
    )

    fun format(context: Context, error: EngineException, accountCountry: String? = null): UserError =
        classify(
            context = context,
            kind = error.kind,
            title = error.title,
            message = error.message,
            detail = error.detail,
            accountCountry = accountCountry,
        )

    fun format(context: Context, task: DownloadTask, accountCountry: String? = null): UserError =
        classify(
            context = context,
            kind = task.errorKind.orEmpty(),
            title = task.error.orEmpty(),
            message = task.error.orEmpty(),
            detail = task.errorDetail.orEmpty(),
            accountCountry = accountCountry,
        )

    fun formatDecrypt(context: Context, error: EngineException): UserError =
        classify(
            context = context,
            kind = error.kind,
            title = error.title,
            message = error.message,
            detail = error.detail,
            accountCountry = null,
            isDecrypt = true,
        )

    fun isMissingSinfMessage(message: String?): Boolean {
        val lower = message?.lowercase() ?: return false
        return lower.contains("sinf")
    }

    internal fun classify(
        context: Context,
        kind: String,
        title: String,
        message: String,
        detail: String,
        accountCountry: String?,
        isDecrypt: Boolean = false,
    ): UserError = classifyWithStrings(
        getString = { resId, args ->
            if (args.isEmpty()) context.getString(resId) else context.getString(resId, *args)
        },
        kind = kind,
        title = title,
        message = message,
        detail = detail,
        accountCountry = accountCountry,
        isDecrypt = isDecrypt,
    )

    internal fun classifyWithStrings(
        getString: (Int, Array<out Any>) -> String,
        kind: String,
        title: String,
        message: String,
        detail: String,
        accountCountry: String?,
        isDecrypt: Boolean = false,
    ): UserError {
        fun str(resId: Int, vararg args: Any): String = getString(resId, args)
        val combined = listOf(title, message, detail).filter { it.isNotBlank() }.joinToString("\n")
        val lower = combined.lowercase()
        val safeDetail = sanitizeTechnicalDetail(detail)

        // 1. Paid app not purchased
        if (
            kind == "PaidAppRequired" ||
            lower.contains("purchasing paid apps is not supported") ||
            lower.contains("paid app requires purchase") ||
            lower.contains("price has changed") ||
            lower.contains("no longer free") ||
            lower.contains("payment information") ||
            lower.contains("billing") ||
            lower.contains("credit card")
        ) {
            return UserError(
                headline = str(R.string.err_title_paid),
                reason = str(R.string.err_msg_paid),
                technicalDetail = safeDetail,
            )
        }

        // 2. Subscription required (e.g. Apple Arcade)
        if (kind == "SubscriptionRequired" || lower.contains("subscription required")) {
            return UserError(
                headline = str(R.string.err_title_subscription),
                reason = str(R.string.err_msg_subscription),
                technicalDetail = safeDetail,
            )
        }

        // 3. Account region unavailable / App Not Available / delisted
        val detectedCountry = extractRegionCode(title, detail) ?: accountCountry?.uppercase()
        if (
            kind == "RegionUnavailable" ||
            (kind == "NotFound" && (lower.contains("account's") || lower.contains("account region") || lower.contains("not available") || lower.contains("storefront"))) ||
            lower.contains("application unavailable in ") ||
            lower.contains("app not available") ||
            lower.contains("item not available") ||
            lower.contains("no longer available")
        ) {
            val reason = if (!detectedCountry.isNullOrBlank()) {
                str(R.string.err_msg_region, Countries.name(detectedCountry))
            } else {
                str(R.string.err_msg_region_generic)
            }
            return UserError(
                headline = str(R.string.err_title_region),
                reason = reason,
                technicalDetail = safeDetail,
            )
        }

        // 4. License required (when auto-license is disabled)
        if (kind == "LicenseRequired" || lower.contains("a license is required")) {
            return UserError(
                headline = str(R.string.err_title_license),
                reason = str(R.string.err_msg_license),
                technicalDetail = safeDetail,
            )
        }

        // 5. Session expired / needs sign-in
        if (
            kind in setOf("AuthenticationRequired", "UnlockRequired", "VerificationRequired") ||
            lower.contains("password token is expired") ||
            lower.contains("account not found in keychain") ||
            lower.contains("your password has changed")
        ) {
            return UserError(
                headline = str(R.string.err_title_session),
                reason = str(R.string.err_msg_session),
                technicalDetail = safeDetail,
                needsSignIn = true,
            )
        }

        // 6. Account disabled/locked or needs official App Store setup/terms
        if (lower.contains("account is disabled") || lower.contains("has been disabled") || lower.contains("locked")) {
            return UserError(
                headline = str(R.string.err_title_account_restricted),
                reason = str(R.string.err_msg_account_restricted),
                technicalDetail = safeDetail,
                needsSignIn = true,
            )
        }
        if (
            lower.contains("terms and conditions") ||
            lower.contains("never been used") ||
            lower.contains("not yet been used") ||
            lower.contains("review your account")
        ) {
            return UserError(
                headline = str(R.string.err_title_account_setup),
                reason = str(R.string.err_msg_account_setup),
                technicalDetail = safeDetail,
            )
        }

        // 7. Missing FairPlay SINF inside the IPA (e.g. legacy unauthenticated update download)
        if (
            lower.contains("sinf manifest source is missing") ||
            lower.contains("no declared or adjacent sinf") ||
            lower.contains("sinf manifest has no paths") ||
            lower.contains("fairplay sinf")
        ) {
            return UserError(
                headline = str(R.string.err_title_missing_sinf),
                reason = str(R.string.err_msg_missing_sinf),
                technicalDetail = safeDetail,
            )
        }

        // 8. FairPlay authorization mismatch
        if (
            kind == "ModelRequired" ||
            lower.contains("enrollment") ||
            lower.contains("authorization does not match")
        ) {
            return UserError(
                headline = str(R.string.err_title_fairplay),
                reason = str(R.string.err_msg_fairplay),
                technicalDetail = safeDetail,
            )
        }

        // 9. Storage full
        if (kind == "StorageFull" || lower.contains("no space left") || lower.contains("not enough disk space")) {
            return UserError(
                headline = str(R.string.err_title_storage),
                reason = str(R.string.err_msg_storage),
                technicalDetail = safeDetail,
            )
        }

        // 10. Network / transport errors
        if (
            kind == "NetworkUnavailable" ||
            lower.contains("timed out") ||
            lower.contains("connection reset") ||
            lower.contains("failed to lookup address") ||
            lower.contains("dns error") ||
            lower.contains("network request did not complete")
        ) {
            return UserError(
                headline = str(R.string.err_title_network),
                reason = str(R.string.err_msg_network),
                technicalDetail = safeDetail,
            )
        }

        // 11. Requested historical version unavailable
        if (lower.contains("does not match the requested version") || lower.contains("external version id")) {
            return UserError(
                headline = str(R.string.err_title_version),
                reason = str(R.string.err_msg_version),
                technicalDetail = safeDetail,
            )
        }

        // 12. Temporarily unavailable
        if (lower.contains("temporarily unavailable") || lower.contains("failure 2059")) {
            return UserError(
                headline = str(R.string.err_title_temp_unavailable),
                reason = str(R.string.err_msg_temp_unavailable),
                technicalDetail = safeDetail,
            )
        }

        // 13. Device signing / ADI verification
        if (lower.contains("device verification setup failed") || lower.contains("adi ") || lower.contains("sap ")) {
            return UserError(
                headline = str(R.string.err_title_signer),
                reason = str(R.string.err_msg_signer),
                technicalDetail = safeDetail,
            )
        }

        // 14. Any other explicit App Store server message
        val storeMsg = extractStoreReason(detail) ?: extractStoreReason(message)
        if (!storeMsg.isNullOrBlank()) {
            return UserError(
                headline = str(R.string.err_title_store),
                reason = str(R.string.err_msg_store, storeMsg),
                technicalDetail = safeDetail,
            )
        }

        // 15. Generic fallback (avoid dumping the unhelpful engine generic boilerplate)
        val isGenericBoilerplate = title.startsWith("Operation could not complete") ||
            message.contains("Private protocol responses are not included")
        val fallbackReason = when {
            !isGenericBoilerplate && message.isNotBlank() -> message
            !safeDetail.isNullOrBlank() && isDecrypt -> safeDetail
            !safeDetail.isNullOrBlank() -> str(R.string.err_msg_store, safeDetail)
            isDecrypt -> str(R.string.err_msg_decrypt_generic)
            else -> str(R.string.err_msg_generic)
        }
        val genericHeadline = if (isDecrypt) {
            str(R.string.err_title_decrypt_generic)
        } else {
            str(R.string.err_title_generic)
        }
        return UserError(
            headline = if (!isGenericBoilerplate && title.isNotBlank()) title else genericHeadline,
            reason = fallbackReason,
            technicalDetail = safeDetail,
        )
    }

    internal fun extractRegionCode(title: String, detail: String): String? =
        regionFromDetail.find(detail)?.groupValues?.get(1)?.uppercase()
            ?: regionFromTitle.find(title)?.groupValues?.get(1)?.uppercase()

    internal fun extractStoreReason(raw: String): String? {
        val matched = storeDetailPrefix.find(raw)?.groupValues?.get(1)?.trim() ?: return null
        return sanitizeTechnicalDetail(matched)
    }

    internal fun sanitizeTechnicalDetail(raw: String): String? {
        val line = raw.lineSequence().firstOrNull { it.isNotBlank() }?.trim() ?: return null
        if (line.length > 220) return null
        val lower = line.lowercase()
        if (lower.contains("://") || lower.contains("token=") || lower.contains("password=")) return null
        return line
    }
}
