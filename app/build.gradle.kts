plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.android)
    alias(libs.plugins.kotlin.compose)
    alias(libs.plugins.kotlin.serialization)
}

// The version comes from git, as in tiann/iDroid: the name is the latest v* tag's ("v1.2.0"
// gives 1.2.0, then "1.2.0-3-gabc1234" on later commits and "-dirty" with uncommitted
// changes); the code is the number of commits, which only grows, so every build installs
// over an older one. The VERSION_NAME and VERSION_CODE environment variables override both
// (a source archive has no git history).
fun git(vararg args: String): String? = runCatching {
    val run = providers.exec {
        commandLine("git", *args)
        workingDir = rootDir
        isIgnoreExitValue = true
    }
    run.standardOutput.asText.get().trim().takeIf { run.result.get().exitValue == 0 && it.isNotEmpty() }
}.getOrNull()

val appVersionName: String = providers.environmentVariable("VERSION_NAME").orNull?.takeIf { it.isNotBlank() }
    ?: git("describe", "--tags", "--match", "v[0-9]*", "--dirty")?.removePrefix("v")
    ?: "1.0.0-dev"
val appVersionCode: Int = providers.environmentVariable("VERSION_CODE").orNull?.toIntOrNull()
    ?: git("rev-list", "--count", "HEAD")?.toIntOrNull()
    ?: 1

// Signing, as in tiann/iDroid: one project key signs every build, debug and release, so each
// build installs over the last one. The key is build/debug.keystore (git-ignored; alias "debug",
// passwords "android"), never ~/.android/debug.keystore. CI writes it from the repository secret
// ANDROID_KEYSTORE (the base64 of the file). Where it is missing (a fresh clone, a pull request
// from a fork) the build makes a new one, which does not install over the project's releases.
val projectKeystore = rootProject.file("build/debug.keystore")
val makeProjectKeystore by tasks.registering(Exec::class) {
    group = "build"
    description = "Makes the project signing key build/debug.keystore when it is missing"
    onlyIf { !projectKeystore.isFile }
    doFirst { projectKeystore.parentFile.mkdirs() }
    executable = File(System.getProperty("java.home"), "bin/keytool").path
    args(
        "-genkeypair", "-keystore", projectKeystore.path, "-storetype", "PKCS12",
        "-storepass", "android", "-keypass", "android", "-alias", "debug",
        "-keyalg", "RSA", "-keysize", "2048", "-validity", "10000", "-dname", "CN=iOS Store",
    )
}
tasks.matching { it.name.startsWith("validateSigning") }.configureEach { dependsOn(makeProjectKeystore) }

android {
    namespace = "com.ipadownload"
    compileSdk = 35
    // NDK r29: C++20 <format>, 16 KB page-size defaults.
    ndkVersion = "29.0.14206865"

    defaultConfig {
        applicationId = "com.wind.iosstore"
        minSdk = 26
        targetSdk = 35
        versionCode = appVersionCode
        versionName = appVersionName
        ndk {
            // The App Store engine (C++ + Unicorn) and iDroid are arm64-only.
            abiFilters += listOf("arm64-v8a")
        }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DANDROID_STL=c++_static")
                cppFlags += listOf("-fexceptions", "-fno-rtti")
            }
        }
    }

    externalNativeBuild {
        cmake {
            // The native engine: app/src/main/cpp -> libipaengine.so
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    signingConfigs {
        create("project") {
            storeFile = projectKeystore
            storePassword = "android"
            keyAlias = "debug"
            keyPassword = "android"
        }
    }

    buildTypes {
        debug {
            applicationIdSuffix = ""
            signingConfig = signingConfigs.getByName("project")
        }
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("project")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    buildFeatures {
        compose = true
        buildConfig = true
    }
    packaging {
        jniLibs {
            keepDebugSymbols += listOf("**/libunicorn.so", "**/libiosstore_mint.so")
            // libiosstore_mint.so is a program the app runs, so it has to be
            // unpacked to the native library folder at install time.
            useLegacyPackaging = true
        }
    }
}

// Build Unicorn (prebuilt shared library + headers used by the CMake engine build)
// when it is missing. libipaengine.so itself is built by externalNativeBuild.
val jniDir = layout.projectDirectory.dir("src/main/jniLibs/arm64-v8a")
val unicornHeaders = rootProject.layout.projectDirectory.file("build/unicorn-src/unicorn-2.1.4/include/unicorn/unicorn.h")
val buildNative by tasks.registering(Exec::class) {
    group = "build"
    description = "Builds libunicorn.so for arm64-v8a (Unicorn 2.1.4, NDK)"
    workingDir = rootProject.projectDir
    commandLine("sh", "scripts/build-native.sh")
    onlyIf {
        !jniDir.file("libunicorn.so").asFile.exists() || !unicornHeaders.asFile.exists()
    }
}
// Build the iPhone key maker (needs Go 1.26.5+, or Go with GOTOOLCHAIN != local so it can fetch
// 1.26.5 automatically). Without a usable Go toolchain the app still builds; it just won't offer
// "Make key from a jailbroken iPhone".
val canBuildMinter = providers.exec {
    commandLine(
        "sh", "-c",
        """
        command -v go >/dev/null 2>&1 || exit 1
        [ "${'$'}{GOTOOLCHAIN:-auto}" = "local" ] || exit 0
        ver=${'$'}(go env GOVERSION 2>/dev/null | sed 's/^go//')
        [ -n "${'$'}ver" ] || exit 1
        [ "${'$'}(printf '%s\n1.26.5\n' "${'$'}ver" | sort -V | head -n 1)" = "1.26.5" ]
        """.trimIndent()
    )
    isIgnoreExitValue = true
}.result.map { it.exitValue == 0 }
val buildMinter by tasks.registering(Exec::class) {
    group = "build"
    description = "Builds libiosstore_mint.so (ipadecrypt credential minting for Android)"
    workingDir = rootProject.projectDir
    inputs.files(
        rootProject.file("scripts/build-minter.sh"),
        rootProject.file("minter/main.go"),
        rootProject.file("minter/device.go"),
        rootProject.file("minter/credmint-progress.patch"),
    )
    outputs.file(jniDir.file("libiosstore_mint.so"))
    commandLine("sh", "scripts/build-minter.sh")
    onlyIf { canBuildMinter.get() }
}
tasks.named("preBuild") { dependsOn(buildNative, buildMinter) }

dependencies {
    implementation(project(":fpauth-cli"))
    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.activity.compose)
    implementation(libs.androidx.lifecycle.runtime.compose)
    implementation(libs.androidx.lifecycle.viewmodel.compose)
    implementation(libs.androidx.lifecycle.service)
    implementation(libs.androidx.navigation.compose)
    implementation(platform(libs.compose.bom))
    implementation(libs.compose.ui)
    implementation(libs.compose.ui.tooling.preview)
    implementation(libs.compose.material3)
    implementation(libs.compose.material.icons)
    implementation(libs.okhttp)
    implementation(libs.kotlinx.serialization.json)
    implementation(libs.kotlinx.coroutines.android)
    implementation(libs.coil.compose)
    debugImplementation(libs.compose.ui.tooling)
    testImplementation(libs.junit)
}
