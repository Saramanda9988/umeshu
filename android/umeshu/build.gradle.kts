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
    publishing { singleVariant("release") { withSourcesJar() } }
    buildFeatures { aidl = true }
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
