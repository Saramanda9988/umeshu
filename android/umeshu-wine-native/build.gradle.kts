plugins {
    id("com.android.library")
    id("maven-publish")
}

android {
    namespace = "io.umeshu.wine.nativelibs"
    compileSdk = 35
    defaultConfig {
        minSdk = 33
        ndk { abiFilters += "arm64-v8a" }
    }
    publishing { singleVariant("release") }
}

// Existing APK builds stage these binaries under :mobile. Package that input
// in the optional AAR as well, preferring an explicitly supplied module binary.
val legacyWineLibraries: List<String> by rootProject.extra
val stageWineLibraries by tasks.registering(Sync::class) {
    duplicatesStrategy = DuplicatesStrategy.EXCLUDE
    from("src/main/jniLibs")
    from(rootProject.file("../apps/mobile/src/main/jniLibs")) {
        include(legacyWineLibraries)
    }
    into(layout.buildDirectory.dir("generated/wineJniLibs"))
}
android.sourceSets["main"].jniLibs.setSrcDirs(listOf(layout.buildDirectory.dir("generated/wineJniLibs")))
tasks.named("preBuild").configure { dependsOn(stageWineLibraries) }

publishing.repositories.maven {
    name = "localRepo"
    url = uri(rootProject.layout.buildDirectory.dir("maven-repo"))
}

val releaseVersion = providers.gradleProperty("umeshuVersion").orElse("0.1.0")

afterEvaluate {
    publishing.publications.create<MavenPublication>("release") {
        from(components["release"])
        groupId = "io.umeshu"
        artifactId = "umeshu-wine-native"
        version = releaseVersion.get()
    }
}
