package com.ipadownload.fpauth

import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.net.Inet4Address
import java.net.NetworkInterface
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketException

data class LanServerInfo(
    val port: Int,
    val lanIp: String?,
    val primaryUrl: String,
    val usbForwardUrl: String,
)

/**
 * Lightweight, zero-dependency HTTP/1.1 server embedded in the Android app so a Mac on the same
 * Wi-Fi network (or connected via `adb forward tcp:<port> tcp:<port>`) can:
 *   1. Download `ipadownload-fpauth` via browser or `curl`
 *   2. Upload the generated `authorization.fpauth` back to Android for instant auto-import
 */
class FpauthLanServer(
    private val toolFile: File,
    private val stagingDir: File,
    private val scope: CoroutineScope,
    private val isAuthorized: () -> Boolean,
    private val onUpload: suspend (File) -> Result<String>,
) {
    private var serverSocket: ServerSocket? = null
    private var acceptJob: Job? = null

    val isRunning: Boolean
        get() = serverSocket?.isClosed == false

    fun start(preferredPort: Int = DEFAULT_PORT): LanServerInfo {
        stop()
        if (!stagingDir.exists()) stagingDir.mkdirs()
        val socket = runCatching { ServerSocket(preferredPort) }
            .getOrElse { ServerSocket(0) }
        serverSocket = socket
        val port = socket.localPort
        val ip = detectLanIpv4()
        val primaryUrl = if (ip != null) "http://$ip:$port" else "http://127.0.0.1:$port"
        val usbForwardUrl = "http://127.0.0.1:$port"

        acceptJob = scope.launch(Dispatchers.IO) {
            while (isActive && !socket.isClosed) {
                val client = try {
                    socket.accept()
                } catch (_: SocketException) {
                    break
                } catch (_: Exception) {
                    continue
                }
                launch(Dispatchers.IO) { handleClient(client, primaryUrl) }
            }
        }

        return LanServerInfo(
            port = port,
            lanIp = ip,
            primaryUrl = primaryUrl,
            usbForwardUrl = usbForwardUrl,
        )
    }

    fun stop() {
        acceptJob?.cancel()
        acceptJob = null
        runCatching { serverSocket?.close() }
        serverSocket = null
    }

    private suspend fun handleClient(client: Socket, baseUrl: String) {
        client.use { socket ->
            socket.soTimeout = 30_000
            val input = BufferedInputStream(socket.getInputStream())
            val output = socket.getOutputStream()

            val headerBytes = readUntilHeadersEnd(input) ?: return
            val headerText = headerBytes.toString(Charsets.ISO_8859_1)
            val lines = headerText.split("\r\n")
            val requestLine = lines.firstOrNull()?.split(' ') ?: return
            if (requestLine.size < 2) return
            val method = requestLine[0].uppercase()
            val rawPath = requestLine[1].substringBefore('?')

            val headers = mutableMapOf<String, String>()
            for (line in lines.drop(1)) {
                val colon = line.indexOf(':')
                if (colon > 0) {
                    val key = line.substring(0, colon).trim().lowercase()
                    val value = line.substring(colon + 1).trim()
                    headers[key] = value
                }
            }

            if (headers["expect"]?.equals("100-continue", ignoreCase = true) == true) {
                output.write("HTTP/1.1 100 Continue\r\n\r\n".toByteArray(Charsets.US_ASCII))
                output.flush()
            }

            when {
                method == "GET" && (rawPath == "/" || rawPath == "/index.html") -> {
                    val html = renderGuideHtml(baseUrl)
                    sendResponse(output, 200, "OK", "text/html; charset=utf-8", html.toByteArray(Charsets.UTF_8))
                }

                method == "GET" && rawPath == "/download/${FpauthCliBundle.BINARY_NAME}" -> {
                    if (!toolFile.isFile) {
                        sendJson(output, 404, """{"ok":false,"error":"macOS CLI 工具未就绪"}""")
                        return
                    }
                    sendFile(output, toolFile, FpauthCliBundle.BINARY_NAME)
                }

                method == "GET" && rawPath == "/status" -> {
                    sendJson(output, 200, """{"imported":${isAuthorized()}}""")
                }

                method == "POST" && rawPath == "/upload" -> {
                    handleUpload(input, output, headers)
                }

                else -> {
                    sendJson(output, 404, """{"ok":false,"error":"Not Found"}""")
                }
            }
        }
    }

    private suspend fun handleUpload(
        input: InputStream,
        output: OutputStream,
        headers: Map<String, String>,
    ) {
        val contentLength = headers["content-length"]?.toLongOrNull()
        if (contentLength == null || contentLength <= 0L) {
            sendJson(output, 400, """{"ok":false,"error":"缺少上传内容或 Content-Length"}""")
            return
        }
        if (contentLength > FpauthCliBundle.MAX_FPAUTH_BYTES + 65_536) {
            sendJson(output, 413, """{"ok":false,"error":"上传文件超过大小限制"}""")
            return
        }

        val rawBody = readExact(input, contentLength.toInt())
            ?: run {
                sendJson(output, 400, """{"ok":false,"error":"读取上传数据中断"}""")
                return
            }

        val contentType = headers["content-type"].orEmpty()
        val payload = if (contentType.contains("multipart/form-data", ignoreCase = true)) {
            extractMultipartFile(rawBody, contentType) ?: run {
                sendJson(output, 400, """{"ok":false,"error":"无法解析表单中的 .fpauth 文件"}""")
                return
            }
        } else {
            rawBody
        }

        val isIphoneKey = payload.size == 16
        if (!isIphoneKey && !FpauthCliBundle.hasFpauthHeader(payload)) {
            sendJson(output, 400, """{"ok":false,"error":"文件格式无效：不是 FairPlay 授权文件（.fpauth）或 16 字节 iPhone 密钥"}""")
            return
        }

        val staged = File(stagingDir, "lan-upload-${System.nanoTime()}.fpauth")
        try {
            staged.writeBytes(payload)
            val result = onUpload(staged)
            result.fold(
                onSuccess = { msg ->
                    sendJson(output, 200, """{"ok":true,"message":"${escapeJson(msg)}"}""")
                },
                onFailure = { err ->
                    val msg = err.message ?: "导入失败"
                    sendJson(output, 400, """{"ok":false,"error":"${escapeJson(msg)}"}""")
                },
            )
        } finally {
            staged.delete()
        }
    }

    private fun extractMultipartFile(body: ByteArray, contentType: String): ByteArray? {
        val boundaryParam = contentType.split(';')
            .map { it.trim() }
            .firstOrNull { it.startsWith("boundary=", ignoreCase = true) }
            ?: return null
        val boundary = boundaryParam.substringAfter('=').trim().removeSurrounding("\"")
        if (boundary.isEmpty()) return null
        val delimiter = "--$boundary".toByteArray(Charsets.ISO_8859_1)
        val headerSep = "\r\n\r\n".toByteArray(Charsets.ISO_8859_1)

        var pos = indexOfBytes(body, delimiter, 0)
        while (pos >= 0) {
            val partStart = pos + delimiter.size
            if (partStart + 2 <= body.size && body[partStart] == '-'.code.toByte() && body[partStart + 1] == '-'.code.toByte()) {
                break
            }
            val headersStart = if (partStart + 2 <= body.size && body[partStart] == '\r'.code.toByte() && body[partStart + 1] == '\n'.code.toByte()) {
                partStart + 2
            } else {
                partStart
            }
            val headersEnd = indexOfBytes(body, headerSep, headersStart)
            if (headersEnd < 0) break
            val dataStart = headersEnd + headerSep.size
            val nextBoundary = indexOfBytes(body, delimiter, dataStart)
            if (nextBoundary < 0) break
            var dataEnd = nextBoundary
            if (dataEnd >= 2 && body[dataEnd - 2] == '\r'.code.toByte() && body[dataEnd - 1] == '\n'.code.toByte()) {
                dataEnd -= 2
            }
            val partHeaders = String(body, headersStart, headersEnd - headersStart, Charsets.ISO_8859_1)
            if (partHeaders.contains("filename=", ignoreCase = true) || dataEnd - dataStart >= 16) {
                return body.copyOfRange(dataStart, dataEnd)
            }
            pos = nextBoundary
        }
        return null
    }

    private fun indexOfBytes(haystack: ByteArray, needle: ByteArray, fromIndex: Int): Int {
        if (needle.isEmpty() || fromIndex < 0 || haystack.size - fromIndex < needle.size) return -1
        val limit = haystack.size - needle.size
        outer@ for (i in fromIndex..limit) {
            for (j in needle.indices) {
                if (haystack[i + j] != needle[j]) continue@outer
            }
            return i
        }
        return -1
    }

    private fun readUntilHeadersEnd(input: InputStream): ByteArray? {
        val out = ByteArrayOutputStream()
        var state = 0
        while (out.size() < 16 * 1024) {
            val b = input.read()
            if (b == -1) return null
            out.write(b)
            state = when (state) {
                0 -> if (b == '\r'.code) 1 else 0
                1 -> if (b == '\n'.code) 2 else if (b == '\r'.code) 1 else 0
                2 -> if (b == '\r'.code) 3 else 0
                3 -> if (b == '\n'.code) return out.toByteArray() else if (b == '\r'.code) 1 else 0
                else -> 0
            }
        }
        return null
    }

    private fun readExact(input: InputStream, length: Int): ByteArray? {
        val buf = ByteArray(length)
        var offset = 0
        while (offset < length) {
            val n = input.read(buf, offset, length - offset)
            if (n <= 0) return null
            offset += n
        }
        return buf
    }

    private fun sendFile(output: OutputStream, file: File, filename: String) {
        val header = buildString {
            append("HTTP/1.1 200 OK\r\n")
            append("Content-Type: application/octet-stream\r\n")
            append("Content-Disposition: attachment; filename=\"$filename\"\r\n")
            append("Content-Length: ${file.length()}\r\n")
            append("Connection: close\r\n\r\n")
        }
        output.write(header.toByteArray(Charsets.US_ASCII))
        file.inputStream().use { input ->
            val buf = ByteArray(64 * 1024)
            while (true) {
                val n = input.read(buf)
                if (n <= 0) break
                output.write(buf, 0, n)
            }
        }
        output.flush()
    }

    private fun sendJson(output: OutputStream, code: Int, jsonBody: String) {
        val reason = when (code) {
            200 -> "OK"
            400 -> "Bad Request"
            404 -> "Not Found"
            413 -> "Payload Too Large"
            else -> "Error"
        }
        sendResponse(output, code, reason, "application/json; charset=utf-8", jsonBody.toByteArray(Charsets.UTF_8))
    }

    private fun sendResponse(
        output: OutputStream,
        code: Int,
        reason: String,
        contentType: String,
        body: ByteArray,
    ) {
        val header = buildString {
            append("HTTP/1.1 $code $reason\r\n")
            append("Content-Type: $contentType\r\n")
            append("Content-Length: ${body.size}\r\n")
            append("Cache-Control: no-store\r\n")
            append("Connection: close\r\n\r\n")
        }
        output.write(header.toByteArray(Charsets.US_ASCII))
        output.write(body)
        output.flush()
    }

    private fun escapeJson(value: String): String = buildString {
        for (ch in value) {
            when (ch) {
                '"' -> append("\\\"")
                '\\' -> append("\\\\")
                '\n' -> append("\\n")
                '\r' -> append("\\r")
                '\t' -> append("\\t")
                else -> append(ch)
            }
        }
    }

    private fun renderGuideHtml(baseUrl: String): String {
        val oneLiner = FpauthCliBundle.buildLanOneLiner(baseUrl)
        val bin = FpauthCliBundle.BINARY_NAME
        return """
<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width,initial-scale=1" />
<title>iOS Store · FairPlay 授权互传</title>
<style>
  body { font-family: -apple-system, BlinkMacSystemFont, "SF Pro Text", sans-serif; background: #f5f7fb; color: #1b2430; margin: 0; padding: 24px; }
  .wrap { max-width: 720px; margin: 0 auto; }
  .card { background: #fff; border-radius: 16px; padding: 20px 24px; margin-bottom: 16px; box-shadow: 0 2px 10px rgba(0,0,0,0.06); }
  h1 { margin: 0 0 8px; font-size: 22px; }
  h2 { margin: 0 0 10px; font-size: 16px; }
  p { margin: 6px 0; color: #4b5563; line-height: 1.5; font-size: 14px; }
  pre { background: #111827; color: #e5e7eb; padding: 12px 14px; border-radius: 10px; overflow-x: auto; font-size: 13px; line-height: 1.5; }
  .btn { display: inline-block; background: #1f6feb; color: #fff; text-decoration: none; border: none; border-radius: 10px; padding: 10px 16px; font-size: 14px; font-weight: 600; cursor: pointer; }
  .btn-secondary { background: #e5edff; color: #1f6feb; }
  .drop { border: 2px dashed #93c5fd; border-radius: 12px; padding: 24px; text-align: center; background: #f8fbff; cursor: pointer; }
  .status { margin-top: 12px; font-weight: 600; font-size: 14px; }
  .ok { color: #1b873f; }
  .err { color: #c62828; }
</style>
</head>
<body>
<div class="wrap">
  <div class="card">
    <h1>iOS Store · Mac FairPlay 授权助手</h1>
    <p>请在登录了同一 Apple ID（Mac App Store）的 Apple 芯片 Mac 上操作，导出 <code>authorization.fpauth</code> 后上传，手机端将自动完成导入。</p>
  </div>
  <div class="card">
    <h2>推荐：Mac 终端一条命令自动完成</h2>
    <p>自动下载工具、生成 <code>.fpauth</code> 并回传导入到手机：</p>
    <pre id="cmd">$oneLiner</pre>
    <button class="btn" onclick="navigator.clipboard.writeText(document.getElementById('cmd').innerText).then(()=>this.innerText='已复制')">复制命令</button>
  </div>
  <div class="card">
    <h2>或者：手动分步操作</h2>
    <p><b>1. 下载可执行文件：</b></p>
    <p><a class="btn btn-secondary" href="/download/$bin">下载 $bin（Apple Silicon macOS）</a></p>
    <p><b>2. 在 Mac 终端生成授权文件：</b></p>
    <pre>cd ~/Downloads &amp;&amp; xattr -dr com.apple.quarantine ./$bin 2&gt;/dev/null; chmod +x ./$bin &amp;&amp; sudo ./$bin -f -o ./authorization.fpauth</pre>
    <p><b>3. 上传生成的 authorization.fpauth 到手机：</b></p>
    <label class="drop" id="drop">
      <input type="file" id="file" accept=".fpauth,*/*" style="display:none" />
      点击选择或将 <code>authorization.fpauth</code> 拖到此处自动导入
    </label>
    <div id="status" class="status"></div>
  </div>
</div>
<script>
  const input = document.getElementById('file');
  const drop = document.getElementById('drop');
  const status = document.getElementById('status');
  async function upload(file) {
    if (!file) return;
    status.className = 'status';
    status.textContent = '正在上传并导入 ' + file.name + ' ...';
    try {
      const res = await fetch('/upload', {
        method: 'POST',
        headers: { 'Content-Type': 'application/octet-stream' },
        body: file
      });
      const data = await res.json();
      if (res.ok && data.ok) {
        status.className = 'status ok';
        status.textContent = '导入成功：' + data.message;
      } else {
        status.className = 'status err';
        status.textContent = '导入失败：' + (data.error || res.statusText);
      }
    } catch (e) {
      status.className = 'status err';
      status.textContent = '网络错误：' + e.message;
    }
  }
  input.addEventListener('change', () => upload(input.files[0]));
  drop.addEventListener('dragover', (e) => { e.preventDefault(); });
  drop.addEventListener('drop', (e) => { e.preventDefault(); upload(e.dataTransfer.files[0]); });
</script>
</body>
</html>
""".trimIndent()
    }

    companion object {
        const val DEFAULT_PORT = 18765

        fun detectLanIpv4(): String? = runCatching {
            val interfaces = NetworkInterface.getNetworkInterfaces()?.toList().orEmpty()
            val candidates = mutableListOf<Pair<Int, String>>()
            for (iface in interfaces) {
                if (!iface.isUp || iface.isLoopback || iface.isVirtual) continue
                val name = iface.name.lowercase()
                val priority = when {
                    name.startsWith("wlan") -> 0
                    name.startsWith("eth") -> 1
                    name.startsWith("ap") || name.startsWith("swlan") -> 2
                    else -> 3
                }
                for (addr in iface.inetAddresses.toList()) {
                    if (addr is Inet4Address && !addr.isLoopbackAddress && !addr.isLinkLocalAddress) {
                        val host = addr.hostAddress ?: continue
                        candidates.add(priority to host)
                    }
                }
            }
            candidates.minByOrNull { it.first }?.second
        }.getOrNull()
    }
}
