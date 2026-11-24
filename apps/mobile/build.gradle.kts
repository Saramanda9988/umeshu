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
    val probes = listOf("pe_probe_x86.exe", "pe_probe_x64.exe")
    val bundled = fileTree("src/main/assets/probes") { include(probes) }
    inputs.files(bundled)
    from(rootProject.file("../target/pe-probe")) {
        include(probes)
        exclude { it.file.name in bundled.files.map { file -> file.name } }
    }
    into(layout.buildDirectory.dir("generated/peAssets/probes"))
}
android.sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("generated/peAssets"))
tasks.named("preBuild").configure { dependsOn(stagePeAssets) }

dependencies { implementation(project(":umeshu")) }
