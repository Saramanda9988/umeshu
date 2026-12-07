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
}

val stagePeAssets by tasks.registering(Sync::class) {
    val peProbes = listOf("pe_probe_x86.exe", "pe_probe_x64.exe")
    val gdiProbes = listOf("gdi_probe_x86.exe", "gdi_probe_x64.exe")
    val dxvkDlls = listOf("d3d9.dll", "d3d11.dll", "dxgi.dll", "d3d10core.dll")
    val midiAssets = listOf("FluidR3Mono_GM.sf3", "FluidR3Mono_License.md")
    val bundled = file("src/main/assets")
    inputs.files(fileTree(bundled) {
        include(
            (peProbes + gdiProbes).map { "probes/$it" } +
                listOf("runtime/ddraw.dll") + midiAssets.map { "runtime/midi/$it" } +
                listOf("x32", "x64").flatMap { arch -> dxvkDlls.map { "runtime/dxvk/$arch/$it" } }
        )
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
    from(rootProject.file("../upstream/src/fluidr3mono")) {
        into("runtime/midi")
        include(midiAssets)
        exclude { bundled.resolve("runtime/midi/${it.file.name}").isFile }
    }
    for (arch in listOf("x32", "x64")) {
        from(rootProject.file("../target/dxvk/$arch")) {
            into("runtime/dxvk/$arch")
            include(dxvkDlls)
            exclude { bundled.resolve("runtime/dxvk/$arch/${it.file.name}").isFile }
        }
    }
}
android.sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("generated/peAssets"))
tasks.named("preBuild").configure { dependsOn(stagePeAssets) }

val legacyWineLibraries: List<String> by rootProject.extra
val stageMobileNativeLibraries by tasks.registering(Sync::class) {
    from("src/main/jniLibs") { exclude(legacyWineLibraries) }
    into(layout.buildDirectory.dir("generated/mobileJniLibs"))
}
android.sourceSets["main"].jniLibs.setSrcDirs(listOf(layout.buildDirectory.dir("generated/mobileJniLibs")))
tasks.named("preBuild").configure { dependsOn(stageMobileNativeLibraries) }

dependencies {
    implementation(project(":umeshu"))
    implementation(project(":umeshu-wine-native"))
}
