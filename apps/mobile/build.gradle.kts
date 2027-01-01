plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "io.umeshu.mobile"
    compileSdk = 35
    ndkVersion = "27.2.12479018"
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    defaultConfig {
        applicationId = "io.umeshu.mobile"
        minSdk = 33
        targetSdk = 35
        versionCode = providers.gradleProperty("umeshuVersionCode").map(String::toInt).orElse(1).get()
        versionName = providers.gradleProperty("umeshuVersion").orElse("0.1.0").get()
        ndk { abiFilters += "arm64-v8a" }
    }
    packaging { jniLibs { useLegacyPackaging = true } }
    androidResources { noCompress += "zst" }
}

val stageProbeAssets by tasks.registering(Sync::class) {
    val peProbes = listOf("pe_probe_x86.exe", "pe_probe_x64.exe")
    val gdiProbes = listOf("gdi_probe_x86.exe", "gdi_probe_x64.exe")
    val dxvkProbes = listOf(
        "dxvk_probe_d3d11.exe",
        "dxvk_probe_d3d10.exe",
        "dxvk_probe_d3d9.exe",
        "dxvk_probe_d3d8.exe",
    ).flatMap { listOf(it, it.removeSuffix(".exe") + "_x64.exe") }
    val bundled = file("src/main/assets")
    inputs.files(fileTree(bundled) {
        include((peProbes + gdiProbes + dxvkProbes).map { "probes/$it" })
    })
    into(layout.buildDirectory.dir("generated/probeAssets"))
    into("probes") {
        exclude { bundled.resolve("probes/${it.file.name}").isFile }
        from(rootProject.file("../../target/pe-probe")) { include(peProbes) }
        from(rootProject.file("../../target/gdi-probe")) { include(gdiProbes) }
        from(rootProject.file("../../target/dxvk-probe")) { include(dxvkProbes) }
        from(rootProject.file("../../tests/gdi-probe")) {
            include(gdiProbes)
            duplicatesStrategy = DuplicatesStrategy.EXCLUDE
        }
    }
}
android.sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("generated/probeAssets"))
tasks.named("preBuild").configure { dependsOn(stageProbeAssets) }

dependencies {
    implementation(project(":umeshu"))
}
