package com.ipadownload.core

import androidx.annotation.Keep
import okhttp3.Call
import okhttp3.ConnectionPool
import okhttp3.CookieJar
import okhttp3.Headers
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.io.InterruptedIOException
import java.net.SocketException
import java.net.SocketTimeoutException
import java.util.concurrent.TimeUnit

/**
 * HTTP transport for the native engine (libipaengine.so calls these methods over JNI).
 *
 * The engine owns cookies, redirects policy and retries; this client keeps no cookies,
 * follows redirects only when asked (never HTTPS -> HTTP) and lets OkHttp decode gzip
 * when the engine requests transparent decompression.
 */
@Keep
object NativeHttp {
    private val base: OkHttpClient = OkHttpClient.Builder()
        .cookieJar(CookieJar.NO_COOKIES)
        .followRedirects(false)
        .followSslRedirects(false)
        .retryOnConnectionFailure(true)
        .connectionPool(ConnectionPool(8, 5, TimeUnit.MINUTES))
        .build()

    /**
     * Prepares an OkHttp call without executing it so the native engine can wire
     * cancellation before DNS/TCP/TLS/header I/O begins.
     */
    @JvmStatic
    fun prepare(
        method: String,
        url: String,
        headers: Array<String>,
        body: ByteArray?,
        followRedirects: Boolean,
        callTimeoutMs: Long,
        connectTimeoutMs: Long,
        readTimeoutMs: Long,
        decompress: Boolean,
    ): NativeHttpCall {
        val client = base.newBuilder()
            .followRedirects(followRedirects)
            .followSslRedirects(false)
            .callTimeout(callTimeoutMs.coerceAtLeast(0), TimeUnit.MILLISECONDS)
            .connectTimeout(connectTimeoutMs.coerceAtLeast(0), TimeUnit.MILLISECONDS)
            .readTimeout(readTimeoutMs.coerceAtLeast(0), TimeUnit.MILLISECONDS)
            .writeTimeout(readTimeoutMs.coerceAtLeast(0), TimeUnit.MILLISECONDS)
            .build()
        val builder = Headers.Builder()
        var hasEncoding = false
        var index = 0
        while (index + 1 < headers.size) {
            val name = headers[index]
            val value = headers[index + 1]
            index += 2
            if (name.equals("Content-Length", ignoreCase = true)) continue
            if (name.equals("Accept-Encoding", ignoreCase = true)) {
                hasEncoding = true
                // Let OkHttp negotiate gzip and decode it transparently.
                if (decompress) continue
            }
            builder.addUnsafeNonAscii(name, value)
        }
        if (!decompress && !hasEncoding) builder.add("Accept-Encoding", "identity")
        val requestBody = when {
            body != null -> body.toRequestBody(null)
            method == "POST" || method == "PUT" || method == "PATCH" -> ByteArray(0).toRequestBody(null)
            else -> null
        }
        val request = Request.Builder()
            .url(url)
            .headers(builder.build())
            .method(method, requestBody)
            .build()
        return NativeHttpCall(client.newCall(request))
    }

    /**
     * Executes a request. [headers] is a flat name/value array. Throws IOException on
     * transport failure (classified by [describe]).
     */
    @JvmStatic
    @Throws(IOException::class)
    fun execute(
        method: String,
        url: String,
        headers: Array<String>,
        body: ByteArray?,
        followRedirects: Boolean,
        callTimeoutMs: Long,
        connectTimeoutMs: Long,
        readTimeoutMs: Long,
        decompress: Boolean,
    ): NativeHttpResponse = prepare(
        method, url, headers, body, followRedirects,
        callTimeoutMs, connectTimeoutMs, readTimeoutMs, decompress,
    ).execute()

    /** "flavor|message" for an exception thrown by [execute] or [NativeHttpResponse.read]. */
    @JvmStatic
    fun describe(error: Throwable): String {
        val message = error.message ?: error.javaClass.simpleName
        val lower = message.lowercase()
        val flavor = when {
            error is SocketTimeoutException -> "timeout"
            error is InterruptedIOException && lower.contains("timeout") -> "timeout"
            error is EOFException -> "eof"
            lower.contains("unexpected end of stream") -> "eof"
            error is SocketException && lower.contains("reset") -> "reset"
            lower.contains("connection reset") -> "reset"
            lower.contains("broken pipe") -> "broken_pipe"
            error is IOException && lower == "canceled" -> "cancelled"
            else -> "other"
        }
        return "$flavor|${error.javaClass.simpleName}: $message"
    }
}

/** A prepared OkHttp call that can be cancelled before or during [execute]. */
@Keep
class NativeHttpCall internal constructor(private val call: Call) {
    @Throws(IOException::class)
    fun execute(): NativeHttpResponse = NativeHttpResponse(call, call.execute())

    fun cancel() {
        call.cancel()
    }
}

/** A response whose body the native engine pulls with [read]. */
@Keep
class NativeHttpResponse internal constructor(private val call: Call, private val response: Response) {
    @JvmField val status: Int = response.code
    @JvmField val url: String = response.request.url.toString()
    @JvmField val contentLength: Long = response.body?.contentLength() ?: -1L
    @JvmField val headers: Array<String> = buildList {
        for ((name, value) in response.headers) {
            add(name)
            add(value)
        }
    }.toTypedArray()

    private val stream: InputStream? = response.body?.byteStream()

    /** Reads up to min(maxLen, buffer.size) bytes; returns -1 at the end of the body. */
    @Throws(IOException::class)
    fun read(buffer: ByteArray, maxLen: Int): Int {
        val input = stream ?: return -1
        val limit = maxLen.coerceIn(0, buffer.size)
        if (limit == 0) return 0
        return input.read(buffer, 0, limit)
    }

    fun cancel() {
        call.cancel()
    }

    fun close() {
        runCatching { response.close() }
    }
}
