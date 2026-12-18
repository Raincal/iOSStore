package com.ipadownload.core

/** Receives JSON progress events from the native engine (any thread). */
fun interface NativeListener {
    fun onEvent(json: String)
}

/**
 * JNI entry points of libipaengine.so (the C++ engine under app/src/main/cpp).
 *
 * Every call returns a JSON envelope: `{"ok":true,"value":...}` or
 * `{"ok":false,"error":{"kind","title","message","action","detail"}}`.
 * [call] blocks; run it off the main thread.
 */
object NativeBridge {
    /** Non-null when the native libraries could not be loaded. */
    val loadError: Throwable?

    init {
        loadError = try {
            // libipaengine.so links libunicorn.so by soname; load it first explicitly.
            System.loadLibrary("unicorn")
            System.loadLibrary("ipaengine")
            null
        } catch (t: Throwable) {
            t
        }
    }

    @JvmStatic
    external fun init(config: String): String

    @JvmStatic
    external fun call(method: String, args: String, operation: Long, listener: NativeListener?): String

    @JvmStatic
    external fun cancel(operation: Long): Boolean
}
