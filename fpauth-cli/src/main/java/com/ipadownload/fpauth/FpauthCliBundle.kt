package com.ipadownload.fpauth

import android.content.ContentValues
import android.content.Context
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import kotlinx.serialization.Serializable
import kotlinx.serialization.json.Json
import java.io.File
import java.security.MessageDigest

@Serializable
data class CliManifest(
    val name: String = FpauthCliBundle.BINARY_NAME,
    val version: String = "1.0.0",
    val arch: String = "aarch64-apple-darwin",
    val size: Long = 0L,
    val sha256: String = "",
)

data class PreparedCliFiles(
    val manifest: CliManifest,
    val internalFile: File,
    val adbToolFile: File,
    val adbDirectory: File,
    val adbPullRemotePath: String,
    val adbPushRemotePath: String,
)

data class AdbStepCommands(
    val oneLiner: String,
    val pullCommand: String,
    val generateCommand: String,
    val pushCommand: String,
)

/**
 * Manages the bundled Apple Silicon macOS `ipadownload-fpauth` CLI executable packaged by `:fpauth-cli`.
 */
object FpauthCliBundle {
    const val BINARY_NAME = "ipadownload-fpauth"
    const val ASSET_PATH = "fpauth/$BINARY_NAME"
    const val MANIFEST_ASSET_PATH = "fpauth/manifest.json"
    const val FPAUTH_FILE_NAME = "authorization.fpauth"
    const val PUBLIC_DOWNLOAD_SUBDIR = "IPADownload"
    private val FPAUTH_MAGIC = "IPATFPA1".toByteArray(Charsets.US_ASCII)
    const val MAX_FPAUTH_BYTES = 8L * 1024 * 1024

    private val json = Json { ignoreUnknownKeys = true }

    fun readManifest(context: Context): CliManifest = runCatching {
        context.assets.open(MANIFEST_ASSET_PATH).bufferedReader().use { reader ->
            json.decodeFromString<CliManifest>(reader.readText())
        }
    }.getOrElse {
        val size = runCatching {
            context.assets.openFd(ASSET_PATH).use { it.length }
        }.getOrDefault(0L)
        CliManifest(size = size)
    }

    /** App-private copy suitable for FileProvider sharing and LAN HTTP serving. */
    fun internalToolFile(context: Context): File =
        File(File(context.filesDir, "fpauth-tool"), BINARY_NAME)

    /**
     * External app-specific directory (`/sdcard/Android/data/<pkg>/files/fpauth`).
     * Accessible to both `adb pull`/`adb push` and this app with zero storage permissions
     * across all Android versions (API 26–36+).
     */
    fun adbDirectory(context: Context): File {
        val dir = context.getExternalFilesDir("fpauth")
            ?: File(context.filesDir, "fpauth-inbox")
        if (!dir.exists()) dir.mkdirs()
        return dir
    }

    fun adbToolFile(context: Context): File = File(adbDirectory(context), BINARY_NAME)

    fun adbInboxFile(context: Context): File = File(adbDirectory(context), FPAUTH_FILE_NAME)

    fun adbPullRemotePath(context: Context): String =
        "/sdcard/Android/data/${context.packageName}/files/fpauth/$BINARY_NAME"

    fun adbPushRemotePath(context: Context): String =
        "/sdcard/Android/data/${context.packageName}/files/fpauth/$FPAUTH_FILE_NAME"

    /**
     * Extracts the bundled macOS CLI executable to both internal storage (for FileProvider/HTTP)
     * and the external ADB directory (for `adb pull`). Skips rewriting when size & SHA-256 already match.
     */
    fun prepareToolFiles(context: Context): PreparedCliFiles {
        val manifest = readManifest(context)
        val internal = internalToolFile(context)
        val adbDir = adbDirectory(context)
        val adbFile = File(adbDir, BINARY_NAME)

        extractAssetIfNeeded(context, internal, manifest)
        extractAssetIfNeeded(context, adbFile, manifest)

        return PreparedCliFiles(
            manifest = manifest.copy(size = if (manifest.size > 0) manifest.size else internal.length()),
            internalFile = internal,
            adbToolFile = adbFile,
            adbDirectory = adbDir,
            adbPullRemotePath = adbPullRemotePath(context),
            adbPushRemotePath = adbPushRemotePath(context),
        )
    }

    /**
     * Saves a copy of the macOS CLI executable to `Download/IPADownload/ipadownload-fpauth`
     * so users can easily browse it in Samsung "我的文件" or transfer via USB MTP / AirDrop bridge.
     */
    fun exportToPublicDownloads(context: Context): String {
        val manifest = readManifest(context)
        val internal = internalToolFile(context)
        extractAssetIfNeeded(context, internal, manifest)

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val resolver = context.contentResolver
            val relativePath = "${Environment.DIRECTORY_DOWNLOADS}/$PUBLIC_DOWNLOAD_SUBDIR/"
            // Remove any prior copy owned by this app so we don't create "(1)" duplicates.
            runCatching {
                resolver.delete(
                    MediaStore.Downloads.EXTERNAL_CONTENT_URI,
                    "${MediaStore.Downloads.RELATIVE_PATH} = ? AND ${MediaStore.Downloads.DISPLAY_NAME} = ?",
                    arrayOf(relativePath, BINARY_NAME),
                )
            }
            val values = ContentValues().apply {
                put(MediaStore.Downloads.DISPLAY_NAME, BINARY_NAME)
                put(MediaStore.Downloads.MIME_TYPE, "application/octet-stream")
                put(MediaStore.Downloads.RELATIVE_PATH, relativePath)
                put(MediaStore.Downloads.IS_PENDING, 1)
            }
            val uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
                ?: error("无法写入系统下载目录")
            try {
                resolver.openOutputStream(uri)?.use { out ->
                    internal.inputStream().use { input -> input.copyTo(out) }
                } ?: error("无法打开下载目录输出流")
                val done = ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) }
                resolver.update(uri, done, null, null)
            } catch (e: Exception) {
                runCatching { resolver.delete(uri, null, null) }
                throw e
            }
            return "Download/$PUBLIC_DOWNLOAD_SUBDIR/$BINARY_NAME"
        } else {
            @Suppress("DEPRECATION")
            val dir = File(
                Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS),
                PUBLIC_DOWNLOAD_SUBDIR,
            )
            if (!dir.exists()) dir.mkdirs()
            val outFile = File(dir, BINARY_NAME)
            internal.copyTo(outFile, overwrite = true)
            return outFile.absolutePath
        }
    }

    fun buildAdbCommands(context: Context): AdbStepCommands {
        val pullRemote = adbPullRemotePath(context)
        val pushRemote = adbPushRemotePath(context)
        val pull = "adb pull $pullRemote ./$BINARY_NAME && chmod +x ./$BINARY_NAME"
        val generate = "sudo ./$BINARY_NAME -f -o ./$FPAUTH_FILE_NAME"
        val push = "adb push ./$FPAUTH_FILE_NAME $pushRemote"
        val oneLiner =
            "adb pull $pullRemote ./$BINARY_NAME && chmod +x ./$BINARY_NAME && sudo ./$BINARY_NAME -f --adb-push --adb-path $pushRemote"
        return AdbStepCommands(
            oneLiner = oneLiner,
            pullCommand = pull,
            generateCommand = generate,
            pushCommand = push,
        )
    }

    fun buildLanOneLiner(baseUrl: String): String {
        val trimmed = baseUrl.trimEnd('/')
        return "curl -fsSL $trimmed/download/$BINARY_NAME -o ./$BINARY_NAME && chmod +x ./$BINARY_NAME && sudo ./$BINARY_NAME -f --upload-url $trimmed/upload"
    }

    fun buildManualMacCommand(): String =
        "xattr -dr com.apple.quarantine ./$BINARY_NAME 2>/dev/null; chmod +x ./$BINARY_NAME && sudo ./$BINARY_NAME -f -o ./$FPAUTH_FILE_NAME"

    /** Fast header & size sanity check before handing a file to the native engine. */
    fun hasFpauthHeader(file: File): Boolean {
        if (!file.isFile) return false
        val len = file.length()
        if (len < 19L || len > MAX_FPAUTH_BYTES) return false
        return runCatching {
            val header = ByteArray(FPAUTH_MAGIC.size)
            file.inputStream().use { input ->
                var read = 0
                while (read < header.size) {
                    val n = input.read(header, read, header.size - read)
                    if (n <= 0) return@use false
                    read += n
                }
                header.contentEquals(FPAUTH_MAGIC)
            }
        }.getOrDefault(false)
    }

    fun hasFpauthHeader(bytes: ByteArray): Boolean {
        if (bytes.size < 19 || bytes.size > MAX_FPAUTH_BYTES) return false
        for (i in FPAUTH_MAGIC.indices) {
            if (bytes[i] != FPAUTH_MAGIC[i]) return false
        }
        return true
    }

    private fun extractAssetIfNeeded(context: Context, destination: File, manifest: CliManifest) {
        destination.parentFile?.mkdirs()
        if (destination.isFile && matchesManifest(destination, manifest)) {
            return
        }
        val tmp = File(destination.parentFile, "${destination.name}.tmp")
        context.assets.open(ASSET_PATH).use { input ->
            tmp.outputStream().use { output -> input.copyTo(output) }
        }
        if (destination.exists()) destination.delete()
        if (!tmp.renameTo(destination)) {
            tmp.copyTo(destination, overwrite = true)
            tmp.delete()
        }
    }

    private fun matchesManifest(file: File, manifest: CliManifest): Boolean {
        if (manifest.size > 0 && file.length() != manifest.size) return false
        if (manifest.sha256.isBlank()) return file.length() > 0
        return sha256Hex(file).equals(manifest.sha256, ignoreCase = true)
    }

    private fun sha256Hex(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(64 * 1024)
        file.inputStream().use { input ->
            while (true) {
                val n = input.read(buf)
                if (n <= 0) break
                digest.update(buf, 0, n)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }
}
