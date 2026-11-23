plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "io.umeshu.stage0"
    compileSdk = 35
    ndkVersion = "27.2.12479018"
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    defaultConfig {
        applicationId = "io.umeshu.stage0"
        minSdk = 33
        targetSdk = 35
        versionCode = 1
        versionName = "0.1"
        ndk { abiFilters += "arm64-v8a" }
    }
    packaging { jniLibs { useLegacyPackaging = true } }
}

val stagePeAssets by tasks.registering(Sync::class) {
    val staged = fileTree("src/main/assets/stage0") { include("stage0_probe_*.exe") }
    inputs.files(staged)
    from(rootProject.file("../target/stage0-pe")) {
        include("stage0_probe_x86.exe", "stage0_probe_x64.exe")
        exclude { it.file.name in staged.files.map { image -> image.name } }
    }
    into(layout.buildDirectory.dir("generated/peAssets/stage0"))
}
android.sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("generated/peAssets"))
tasks.named("preBuild").configure { dependsOn(stagePeAssets) }

dependencies { implementation(project(":umeshu")) }
