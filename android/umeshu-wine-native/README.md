# Umeshu Wine native libraries

This optional AAR packages the Android ARM64 Wine loader, wineserver, Unix modules, FreeType and FFmpeg. Supply the matching Bionic binaries in `src/main/jniLibs/arm64-v8a/`. The build also accepts the existing Wine binaries staged under `apps/mobile/src/main/jniLibs/arm64-v8a/`. A clean checkout contains no Wine binaries.

With the Android toolchain and runtime JNI dependencies available, run the following from `android/` to publish both release artifacts to the local Maven repository.

```sh
./gradlew :umeshu:publishToMavenLocal :umeshu-wine-native:publishToMavenLocal
```

An embedding app can declare both dependencies and enable native library extraction so Android exposes the Wine executables through `applicationInfo.nativeLibraryDir`.

```kotlin
dependencies {
    implementation("io.umeshu:umeshu-runtime:0.1.0")
    implementation("io.umeshu:umeshu-wine-native:0.1.0")
}
android.packaging.jniLibs.useLegacyPackaging = true
```

Create the runtime with `DefaultUmeshuRuntime(context, UmeshuRuntimeConfig.forRoot(context, rootDir))`. Install the matching Wine PE tree and guest translator with `runtime.components`. Archive entries are relative to the component directory, for example `lib/wine/aarch64-windows/ntdll.dll` for Wine PE and `d3d9.dll` for a DXVK architecture. Call `runtime.backendInfo()` to inspect staged components before launch.
