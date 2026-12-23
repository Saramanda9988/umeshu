# Keep JNI entrypoints and Activity / AIDL boundaries under host R8 shrinking.
-keep class io.umeshu.runtime.BundleInputStream { *; }
-keep class io.umeshu.runtime.UmeshuHostBridge { *; }
-keep class io.umeshu.runtime.ui.UmeshuGameActivity { *; }
-keep interface io.umeshu.runtime.plugin.** { *; }
-keep class io.umeshu.runtime.plugin.** { *; }
