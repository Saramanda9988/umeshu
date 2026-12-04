plugins {
    id("com.android.library") version "8.7.3" apply false
    id("com.android.application") version "8.7.3" apply false
    id("org.jetbrains.kotlin.android") version "2.0.21" apply false
}

// Wine's existing APK staging directory also contains the sample's optional Turnip driver.
val legacyWineLibraries by extra(listOf(
    "arm64-v8a/libwine*.so",
    "arm64-v8a/libfreetype.so",
    "arm64-v8a/libavcodec.so",
    "arm64-v8a/libavformat.so",
    "arm64-v8a/libavutil.so",
))
