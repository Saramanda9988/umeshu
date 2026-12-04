plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "io.umeshu.plugin"
    compileSdk = 35
    ndkVersion = "27.2.12479018"

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    defaultConfig {
        applicationId = "io.umeshu.plugin"
        minSdk = 33
        targetSdk = 35
        versionCode = 1
        versionName = "0.1"
        ndk { abiFilters += "arm64-v8a" }
    }
    packaging { jniLibs { useLegacyPackaging = true } }
}

val pluginAssets = layout.buildDirectory.dir("generated/pluginAssets")
val stagePluginAssets by tasks.registering(Sync::class) {
    into(pluginAssets)
    from(rootProject.file("../target/cnc-ddraw")) {
        include("ddraw.dll")
        into("runtime")
    }
    from(rootProject.file("../target/dxvk")) {
        include("x32/*.dll", "x64/*.dll")
        into("runtime/dxvk")
    }
    from(rootProject.file("../upstream/src/fluidr3mono")) {
        include("FluidR3Mono_GM.sf3", "FluidR3Mono_License.md")
        into("runtime/midi")
    }
}
android.sourceSets["main"].assets.srcDir(pluginAssets)
tasks.named("preBuild").configure { dependsOn(stagePluginAssets) }

dependencies {
    implementation(project(":umeshu"))
    implementation(project(":umeshu-wine-native"))
}
