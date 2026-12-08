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
        versionCode = providers.gradleProperty("umeshuVersionCode").map(String::toInt).orElse(1).get()
        versionName = providers.gradleProperty("umeshuVersion").orElse("0.1.0").get()
        ndk { abiFilters += "arm64-v8a" }
    }
    packaging { jniLibs { useLegacyPackaging = true } }
    androidResources { noCompress += "zip" }
}

dependencies {
    implementation(project(":umeshu"))
}
