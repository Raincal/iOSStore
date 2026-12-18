plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.android)
    alias(libs.plugins.kotlin.compose)
    alias(libs.plugins.kotlin.serialization)
}

android {
    namespace = "com.ipadownload"
    compileSdk = 35
    // NDK r29: C++20 <format>, 16 KB page-size defaults.
    ndkVersion = "29.0.14206865"

    defaultConfig {
        applicationId = "com.wind.iosstore"
        minSdk = 26
        targetSdk = 35
        versionCode = 1
        versionName = "1.0.0"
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

    buildTypes {
        debug {
            applicationIdSuffix = ""
        }
        release {
            isMinifyEnabled = false
            // Convenience: installable without a separate keystore. Replace for distribution.
            signingConfig = signingConfigs.getByName("debug")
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
            keepDebugSymbols += listOf("**/libunicorn.so")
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
tasks.named("preBuild") { dependsOn(buildNative) }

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
