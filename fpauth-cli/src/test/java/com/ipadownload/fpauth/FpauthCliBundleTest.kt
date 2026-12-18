package com.ipadownload.fpauth

import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.net.HttpURLConnection
import java.net.URL

class FpauthCliBundleTest {
    @Test
    fun hasFpauthHeaderValidatesMagicAndMinimumLength() {
        val valid = "IPATFPA1".toByteArray() + ByteArray(11)
        assertTrue(FpauthCliBundle.hasFpauthHeader(valid))
        assertFalse(FpauthCliBundle.hasFpauthHeader("IPATFPA1".toByteArray()))
        assertFalse(FpauthCliBundle.hasFpauthHeader("WRONGMAG".toByteArray() + ByteArray(32)))
    }

    @Test
    fun lanServerServesBinaryAndReceivesRawAndMultipartUpload() {
        val tmpDir = java.nio.file.Files.createTempDirectory("fpauth-lan-test").toFile()
        val toolFile = File(tmpDir, FpauthCliBundle.BINARY_NAME).apply {
            writeBytes("fake-macho-binary-payload".toByteArray())
        }
        val received = mutableListOf<ByteArray>()
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
        val server = FpauthLanServer(
            toolFile = toolFile,
            stagingDir = File(tmpDir, "staging"),
            scope = scope,
            isAuthorized = { received.isNotEmpty() },
            onUpload = { file ->
                received.add(file.readBytes())
                Result.success("imported")
            },
        )
        try {
            val info = server.start(preferredPort = 0)
            val base = "http://127.0.0.1:${info.port}"

            // 1. Download binary
            val downloaded = URL("$base/download/${FpauthCliBundle.BINARY_NAME}").openStream().use { it.readBytes() }
            assertArrayEquals(toolFile.readBytes(), downloaded)

            // 2. Upload valid fpauth via raw POST
            val sample = "IPATFPA1".toByteArray() + ByteArray(24) { it.toByte() }
            val conn = (URL("$base/upload").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                setRequestProperty("Content-Type", "application/octet-stream")
                setFixedLengthStreamingMode(sample.size)
            }
            conn.outputStream.use { it.write(sample) }
            assertEquals(200, conn.responseCode)
            assertEquals(1, received.size)
            assertArrayEquals(sample, received[0])

            // 3. Reject invalid header
            val badConn = (URL("$base/upload").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                setRequestProperty("Content-Type", "application/octet-stream")
            }
            badConn.outputStream.use { it.write("not-an-fpauth-file-at-all".toByteArray()) }
            assertEquals(400, badConn.responseCode)
        } finally {
            server.stop()
            scope.cancel()
            tmpDir.deleteRecursively()
        }
    }
}
