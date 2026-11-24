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
        versionCode = 1
        versionName = "0.1"
        ndk { abiFilters += "arm64-v8a" }
    }
    packaging { jniLibs { useLegacyPackaging = true } }
}

val stagePeAssets by tasks.registering(Sync::class) {
    val peProbes = listOf("pe_probe_x86.exe", "pe_probe_x64.exe")
    val gdiProbes = listOf("gdi_probe_x86.exe", "gdi_probe_x64.exe")
    val bundled = file("src/main/assets")
    inputs.files(fileTree(bundled) {
        include((peProbes + gdiProbes).map { "probes/$it" } + "runtime/ddraw.dll")
    })
    into(layout.buildDirectory.dir("generated/peAssets"))
    into("probes") {
        exclude { bundled.resolve("probes/${it.file.name}").isFile }
        from(rootProject.file("../target/pe-probe")) { include(peProbes) }
        from(rootProject.file("../target/gdi-probe")) { include(gdiProbes) }
        from(rootProject.file("../tests/gdi-probe")) {
            include(gdiProbes)
            duplicatesStrategy = DuplicatesStrategy.EXCLUDE
        }
    }
    from(rootProject.file("../target/cnc-ddraw")) {
        into("runtime")
        include("ddraw.dll")
        exclude { bundled.resolve("runtime/ddraw.dll").isFile }
    }
}
android.sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("generated/peAssets"))
tasks.named("preBuild").configure { dependsOn(stagePeAssets) }

dependencies { implementation(project(":umeshu")) }
