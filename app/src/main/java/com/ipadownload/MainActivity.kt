package com.ipadownload

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.core.content.ContextCompat
import com.ipadownload.data.AppStoreApi
import com.ipadownload.ui.IpaDownloadRoot
import com.ipadownload.ui.theme.IpaTheme
import kotlinx.coroutines.flow.MutableStateFlow

class MainActivity : ComponentActivity() {
    /** Deep-link requests (tab to open / app to show / .fpauth to import) delivered to the Compose tree. */
    val pendingLink = MutableStateFlow<Link?>(null)

    data class Link(
        val tab: String? = null,
        val appId: Long? = null,
        val country: String? = null,
        val importFpauthUri: Uri? = null,
    )

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        // A recreated activity (rotation, dark mode) must not replay its launch link.
        if (savedInstanceState == null) handle(intent)
        requestNotificationPermission()
        val graph = (application as IpaApp).graph
        setContent {
            IpaTheme {
                Surface(color = MaterialTheme.colorScheme.background) {
                    IpaDownloadRoot(graph = graph, pendingLink = pendingLink)
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handle(intent)
    }

    private fun handle(intent: Intent?) {
        intent ?: return
        intent.getStringExtra(EXTRA_TAB)?.let { pendingLink.value = Link(tab = it) }
        val data = intent.dataString
        when (intent.action) {
            Intent.ACTION_VIEW -> {
                if (data != null && data.startsWith("https://apps.apple.com")) {
                    AppStoreApi.appIdFromLink(data)?.let { id ->
                        pendingLink.value = Link(appId = id, country = AppStoreApi.countryFromLink(data))
                    }
                } else {
                    intent.data?.let { uri ->
                        pendingLink.value = Link(importFpauthUri = uri)
                    }
                }
            }
            Intent.ACTION_SEND -> {
                @Suppress("DEPRECATION")
                val stream: Uri? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    intent.getParcelableExtra(Intent.EXTRA_STREAM, Uri::class.java)
                } else {
                    intent.getParcelableExtra(Intent.EXTRA_STREAM)
                }
                stream?.let { uri ->
                    pendingLink.value = Link(importFpauthUri = uri)
                }
            }
        }
    }

    private fun requestNotificationPermission() {
        if (Build.VERSION.SDK_INT >= 33 &&
            ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }
    }

    companion object {
        const val EXTRA_TAB = "tab"
    }
}
