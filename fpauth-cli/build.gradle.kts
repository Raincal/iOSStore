plugins {
    alias(libs.plugins.android.library)
    alias(libs.plugins.kotlin.android)
    alias(libs.plugins.kotlin.serialization)
}

val generatedFpauthAssetsDir = layout.buildDirectory.dir("generated/fpauthAssets")
val cargoTargetDir = layout.buildDirectory.dir("cargo-target")
// Assets already built on a Mac (CI builds the APK on Linux); used as they are.
val prebuiltFpauthAssetsDir = providers.environmentVariable("FPAUTH_ASSETS_DIR").orNull?.takeIf { it.isNotBlank() }

val buildMacFpauthCli by tasks.registering(Exec::class) {
    group = "build"
    description = "Compiles the Apple Silicon macOS ipadownload-fpauth CLI and packages it into Android assets"
    workingDir = projectDir

    inputs.file("rust/Cargo.toml")
    inputs.file("rust/Cargo.lock")
    inputs.dir("rust/src")
    inputs.file("scripts/build-mac-cli.sh")
    outputs.dir(generatedFpauthAssetsDir)

    // The Mac exporter can only be built on macOS. Elsewhere, skip it; the app still
    // works with an iPhone key and just can't hand out the Mac tool.
    onlyIf {
        prebuiltFpauthAssetsDir == null && (
            System.getProperty("os.name").startsWith("Mac") ||
                generatedFpauthAssetsDir.get().file("fpauth/manifest.json").asFile.exists()
            )
    }

    commandLine(
        "sh",
        "scripts/build-mac-cli.sh",
        generatedFpauthAssetsDir.get().asFile.absolutePath,
        cargoTargetDir.get().asFile.absolutePath,
    )
}

android {
    namespace = "com.ipadownload.fpauth"
    compileSdk = 35

    defaultConfig {
        minSdk = 26
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }

    sourceSets {
        getByName("main") {
            assets.srcDir(prebuiltFpauthAssetsDir ?: generatedFpauthAssetsDir)
        }
    }
}

tasks.named("preBuild") {
    dependsOn(buildMacFpauthCli)
}
tasks.configureEach {
    if (name.startsWith("generate") && name.endsWith("Assets") ||
        name.startsWith("merge") && name.endsWith("Assets") ||
        name.startsWith("package") && name.endsWith("Assets")
    ) {
        dependsOn(buildMacFpauthCli)
    }
}

dependencies {
    implementation(libs.androidx.core.ktx)
    implementation(libs.kotlinx.serialization.json)
    implementation(libs.kotlinx.coroutines.android)
    testImplementation(libs.junit)
}
