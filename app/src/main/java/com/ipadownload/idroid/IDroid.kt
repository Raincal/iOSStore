package com.ipadownload.idroid

import android.content.ClipData
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import androidx.core.content.FileProvider
import java.io.File

/**
 * iDroid (github.com/tiann/iDroid) runs iOS on Android. Its exported
 * `InstallActivity` accepts an IPA via ACTION_SEND / EXTRA_STREAM (content URI
 * whose display name ends with ".ipa") and installs it to the iOS Home Screen.
 * Only decrypted (or never-encrypted) IPAs can run there.
 */
object IDroid {
    const val PACKAGE = "dev.idroid.panel"
    private const val INSTALL_ACTIVITY = "dev.idroid.panel.InstallActivity"
    const val RELEASES_URL = "https://github.com/tiann/iDroid/releases/latest"

    data class Info(val installed: Boolean, val versionName: String? = null)

    fun info(context: Context): Info = try {
        val packageInfo = if (Build.VERSION.SDK_INT >= 33) {
            context.packageManager.getPackageInfo(PACKAGE, PackageManager.PackageInfoFlags.of(0))
        } else {
            @Suppress("DEPRECATION")
            context.packageManager.getPackageInfo(PACKAGE, 0)
        }
        Info(true, packageInfo.versionName)
    } catch (_: PackageManager.NameNotFoundException) {
        Info(false)
    }

    fun uriFor(context: Context, file: File): Uri =
        FileProvider.getUriForFile(context, "${context.packageName}.files", file)

    fun installIntent(context: Context, file: File, appName: String): Intent {
        require(file.isFile) { "安装包不存在：${file.name}" }
        require(file.name.endsWith(".ipa", ignoreCase = true)) { "iDroid 只接受 .ipa 文件" }
        val displayName = installDisplayName(appName, file.name)
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.files", file, displayName)
        val intent = Intent(Intent.ACTION_SEND).apply {
            component = ComponentName(PACKAGE, INSTALL_ACTIVITY)
            type = "application/octet-stream"
            putExtra(Intent.EXTRA_STREAM, uri)
            clipData = ClipData.newRawUri(displayName, uri)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        context.grantUriPermission(PACKAGE, uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
        return intent
    }

    /** Hand the IPA to iDroid's installer. Throws when iDroid is missing. */
    fun install(context: Context, file: File, appName: String) {
        context.startActivity(installIntent(context, file, appName))
    }

    fun openLauncher(context: Context): Boolean {
        val intent = context.packageManager.getLaunchIntentForPackage(PACKAGE) ?: return false
        context.startActivity(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        return true
    }

    fun openReleases(context: Context) {
        context.startActivity(
            Intent(Intent.ACTION_VIEW, Uri.parse(RELEASES_URL)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        )
    }

    /** Generic share sheet for the IPA (other installers, file managers, cloud drives). */
    fun share(context: Context, file: File) {
        val uri = uriFor(context, file)
        val send = Intent(Intent.ACTION_SEND).apply {
            type = "application/octet-stream"
            putExtra(Intent.EXTRA_STREAM, uri)
            clipData = ClipData.newRawUri(file.name, uri)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        context.startActivity(
            Intent.createChooser(send, file.name).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        )
    }
}
