package com.ipadownload.ui.me

import android.content.Intent
import android.net.Uri
import androidx.annotation.RawRes
import androidx.annotation.StringRes
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.ExpandLess
import androidx.compose.material.icons.rounded.ExpandMore
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.ipadownload.R
import com.ipadownload.ui.components.SectionCard
import com.ipadownload.ui.components.SettingsGroup
import com.ipadownload.ui.components.StatusPill
import com.ipadownload.ui.components.TopBar
import com.ipadownload.ui.theme.StatusColors

private data class LicenseNotice(
    val name: String,
    val license: String,
    val copyright: String,
    val url: String? = null,
    val note: String? = null,
)

private data class NoticeSection(
    @StringRes val titleRes: Int,
    val items: List<LicenseNotice>,
)

private val noticeSections = listOf(
    NoticeSection(
        titleRes = R.string.licenses_section_app,
        items = listOf(
            LicenseNotice(
                name = "iOS Store (IPADownload)",
                license = "MIT",
                copyright = "Copyright (c) 2026 WindySha",
            ),
        ),
    ),
    NoticeSection(
        titleRes = R.string.licenses_section_ported,
        items = listOf(
            LicenseNotice(
                name = "ipatool-rs (v0.3.6)",
                license = "MIT",
                copyright = "Copyright (c) 2021 Majd Alfhaily\nCopyright (c) 2026 AtomSprout",
                url = "https://github.com/everettjf/ipatool-rs",
            ),
            LicenseNotice(
                name = "ipatool",
                license = "MIT",
                copyright = "Copyright (c) 2021 Majd Alfhaily",
                url = "https://github.com/majd/ipatool",
            ),
            LicenseNotice(
                name = "UnfairPlay",
                license = "MIT",
                copyright = "Copyright (c) 2021 Majd Alfhaily",
                url = "https://github.com/DrWhax/unfairplay",
            ),
            LicenseNotice(
                name = "ipadecrypt (0623c6c)",
                license = "MIT",
                copyright = "Copyright (c) 2026 londek",
                url = "https://github.com/londek/ipadecrypt",
                note = "iPhone key unwrap logic and credential minting wrapper (libiosstore_mint.so)",
            ),
            LicenseNotice(
                name = "rust-plist (1.10.3)",
                license = "MIT",
                copyright = "Copyright (c) 2015 Edward Barnard",
                url = "https://github.com/ebarnard/rust-plist",
            ),
            LicenseNotice(
                name = "zip (9.1.2)",
                license = "MIT",
                copyright = "Copyright (c) 2014 Mathijs van de Nes",
                url = "https://github.com/zip-rs/zip2",
            ),
            LicenseNotice(
                name = "apfs (0.4.1) & cmpfs (0.1.0)",
                license = "MIT",
                copyright = "Copyright (c) 2026 Dil4rd",
                url = "https://github.com/Dil4rd/dpp",
            ),
            LicenseNotice(
                name = "lzfse_rust (0.2)",
                license = "MIT",
                copyright = "Copyright (c) 2020 Vin Singh Ghataore",
                url = "https://github.com/shampoofactory/lzfse_rust",
                note = "MIT OR Apache-2.0 (used under MIT)",
            ),
        ),
    ),
    NoticeSection(
        titleRes = R.string.licenses_section_android,
        items = listOf(
            LicenseNotice(
                name = "AndroidX & Jetpack Compose",
                license = "Apache-2.0",
                copyright = "Copyright The Android Open Source Project",
                url = "https://developer.android.com/jetpack",
                note = "core-ktx, activity-compose, lifecycle, navigation-compose, ui, material3, material-icons-extended",
            ),
            LicenseNotice(
                name = "Kotlin, kotlinx.coroutines & kotlinx.serialization",
                license = "Apache-2.0",
                copyright = "Copyright JetBrains s.r.o. and Kotlin Programming Language contributors",
                url = "https://github.com/JetBrains/kotlin",
            ),
            LicenseNotice(
                name = "OkHttp",
                license = "Apache-2.0",
                copyright = "Copyright Square, Inc.",
                url = "https://github.com/square/okhttp",
            ),
            LicenseNotice(
                name = "Coil",
                license = "Apache-2.0",
                copyright = "Copyright Coil Contributors",
                url = "https://github.com/coil-kt/coil",
            ),
        ),
    ),
    NoticeSection(
        titleRes = R.string.licenses_section_rust,
        items = listOf(
            LicenseNotice(
                name = "Rust crates (ipadownload-fpauth)",
                license = "MIT / Apache-2.0",
                copyright = "Copyright their respective authors",
                note = "aes, anyhow, libc, md-5, plist, sha2, subtle, tempfile, zeroize",
            ),
        ),
    ),
    NoticeSection(
        titleRes = R.string.licenses_section_native,
        items = listOf(
            LicenseNotice(
                name = "Unicorn Engine (v2.1.4)",
                license = "GPLv2",
                copyright = "Copyright Unicorn Engine / QEMU contributors",
                url = "https://github.com/unicorn-engine/unicorn",
                note = "libunicorn.so is licensed under GNU GPLv2 (public header unicorn.h is LGPLv2)",
            ),
            LicenseNotice(
                name = "fairplay-decrypt (d81d98b1)",
                license = "GPL-3.0",
                copyright = "Copyright Ethan Arbuckle and contributors",
                url = "https://github.com/EthanArbuckle/fairplay-decrypt",
                note = "iPhone helper binaries embedded in libiosstore_mint.so (fetched via ipadecrypt at build time)",
            ),
            LicenseNotice(
                name = "Go libraries (libiosstore_mint.so)",
                license = "BSD / MIT",
                copyright = "Copyright their respective authors",
                note = "golang.org/x/crypto (BSD-3-Clause), github.com/pkg/sftp (BSD-2-Clause), howett.net/plist (MIT)",
            ),
        ),
    ),
)

@Composable
fun OpenSourceLicensesScreen(onBack: () -> Unit) {
    val context = LocalContext.current
    val openUrl: (String) -> Unit = { url ->
        runCatching {
            context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
        }
    }

    Column(Modifier.fillMaxSize()) {
        TopBar(title = stringResource(R.string.licenses_title), onBack = onBack)
        Column(
            Modifier
                .weight(1f)
                .verticalScroll(rememberScrollState()),
        ) {
            Text(
                stringResource(R.string.licenses_intro),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 22.dp, vertical = 6.dp),
            )

            noticeSections.forEach { section ->
                SettingsGroup(stringResource(section.titleRes)) {
                    section.items.forEachIndexed { index, item ->
                        if (index > 0) {
                            HorizontalDivider(
                                modifier = Modifier.padding(horizontal = 14.dp),
                                color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.6f),
                            )
                        }
                        NoticeRow(
                            item = item,
                            onClick = item.url?.let { url -> { openUrl(url) } },
                        )
                    }
                }
            }

            SettingsGroup(stringResource(R.string.licenses_section_texts)) {
                ExpandableLicenseText(
                    title = "MIT License",
                    rawRes = R.raw.license_mit,
                )
                HorizontalDivider(
                    modifier = Modifier.padding(horizontal = 14.dp),
                    color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.6f),
                )
                ExpandableLicenseText(
                    title = "Apache License, Version 2.0",
                    rawRes = R.raw.license_apache_2_0,
                )
            }

            SectionCard(title = stringResource(R.string.licenses_section_trademarks)) {
                Text(
                    stringResource(R.string.licenses_trademarks_body),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }

            Spacer(Modifier.height(20.dp))
        }
    }
}

@Composable
private fun NoticeRow(
    item: LicenseNotice,
    onClick: (() -> Unit)?,
) {
    val pillColor = when {
        item.license.contains("GPL") -> StatusColors.warning
        item.license.contains("Apache") -> MaterialTheme.colorScheme.secondary
        else -> MaterialTheme.colorScheme.primary
    }
    Column(
        Modifier
            .fillMaxWidth()
            .then(if (onClick != null) Modifier.clickable(onClick = onClick) else Modifier)
            .padding(horizontal = 14.dp, vertical = 11.dp),
    ) {
        Row(
            Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                item.name,
                style = MaterialTheme.typography.bodyLarge,
                color = MaterialTheme.colorScheme.onSurface,
                modifier = Modifier.weight(1f),
            )
            Spacer(Modifier.width(8.dp))
            StatusPill(item.license, pillColor)
        }
        Spacer(Modifier.height(3.dp))
        Text(
            item.copyright,
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        if (!item.note.isNullOrBlank()) {
            Spacer(Modifier.height(2.dp))
            Text(
                item.note,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.outline,
            )
        }
        if (!item.url.isNullOrBlank()) {
            Spacer(Modifier.height(2.dp))
            Text(
                item.url,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.primary,
            )
        }
    }
}

@Composable
private fun ExpandableLicenseText(
    title: String,
    @RawRes rawRes: Int,
) {
    val context = LocalContext.current
    var expanded by remember { mutableStateOf(false) }
    val text = remember(expanded, rawRes) {
        if (!expanded) "" else context.resources.openRawResource(rawRes).bufferedReader().use { it.readText() }
    }

    Column(Modifier.fillMaxWidth()) {
        Row(
            Modifier
                .fillMaxWidth()
                .clickable { expanded = !expanded }
                .padding(horizontal = 14.dp, vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Column(Modifier.weight(1f)) {
                Text(title, style = MaterialTheme.typography.bodyLarge)
                Text(
                    stringResource(if (expanded) R.string.detail_collapse else R.string.licenses_tap_to_view),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            Icon(
                if (expanded) Icons.Rounded.ExpandLess else Icons.Rounded.ExpandMore,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.size(20.dp),
            )
        }
        AnimatedVisibility(visible = expanded) {
            Surface(
                color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.55f),
                shape = MaterialTheme.shapes.medium,
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(start = 12.dp, end = 12.dp, bottom = 12.dp),
            ) {
                SelectionContainer {
                    Text(
                        text = text,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 11.sp,
                        lineHeight = 15.sp,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(12.dp),
                    )
                }
            }
        }
    }
}
