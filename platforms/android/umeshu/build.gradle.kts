plugins {
    id("com.android.library")
    id("maven-publish")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "io.umeshu.runtime"
    compileSdk = 35
    ndkVersion = "27.2.12479018"

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    defaultConfig {
        minSdk = 33
        consumerProguardFiles("consumer-rules.pro")
        ndk { abiFilters += "arm64-v8a" }
        externalNativeBuild { cmake { arguments += "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON" } }
    }
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
    androidResources {
        // Stream the compressed runtime from the APK without a second compression layer.
        noCompress += "zst"
    }
    publishing { singleVariant("release") { withSourcesJar() } }
    buildFeatures { aidl = true }
}

// Bundle all-in-one native libraries (Rust + Wine Unix + Turnip + Mesa Zink) and
// compressed runtime payload (Wine PE + FEX + DXVK + cnc-ddraw + MIDI) into the single AAR.
val stagedRuntimeJniLibs = layout.buildDirectory.dir("generated/runtimeJniLibs")
val stageRuntimeJniLibs by tasks.registering(Sync::class) {
    duplicatesStrategy = DuplicatesStrategy.EXCLUDE
    from("src/main/jniLibs")
    from(rootProject.file("../../target/turnip")) {
        include("libvulkan_freedreno.so")
        into("arm64-v8a")
    }
    from(rootProject.file("../../target/zink")) {
        include("*.so")
        exclude("libEGL.so", "libGLESv2.so", "libGLESv1_CM.so", "libvulkan.so")
        into("arm64-v8a")
    }
    into(stagedRuntimeJniLibs)
}
android.sourceSets["main"].jniLibs.setSrcDirs(listOf(stagedRuntimeJniLibs))

val stagedRuntimeAssets = layout.buildDirectory.dir("generated/runtimeAssets")
val stageRuntimeAssets by tasks.registering(Sync::class) {
    into(stagedRuntimeAssets)
    from(rootProject.file("../../upstream/src/zstd/LICENSE")) {
        rename { "zstd-LICENSE.txt" }
        into("licenses")
    }
    from(rootProject.file("../../target/runtime-bundle")) {
        include("umeshu-runtime-bundle.zip.zst", "umeshu-runtime-bundle.json")
        into("runtime")
    }
}
android.sourceSets["main"].assets.srcDir(stagedRuntimeAssets)
tasks.named("preBuild").configure {
    dependsOn(stageRuntimeJniLibs, stageRuntimeAssets)
}

publishing.repositories.maven {
    name = "localRepo"
    url = uri(rootProject.layout.buildDirectory.dir("maven-repo"))
}

val releaseVersion = providers.gradleProperty("umeshuVersion").orElse("0.1.0")

afterEvaluate {
    publishing.publications.create<MavenPublication>("release") {
        from(components["release"])
        groupId = "io.umeshu"
        artifactId = "umeshu-runtime"
        version = releaseVersion.get()
    }
}
