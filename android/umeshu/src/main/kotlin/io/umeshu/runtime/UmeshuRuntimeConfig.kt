package io.umeshu.runtime

import android.content.Context
import java.io.File

data class UmeshuRuntimeConfig(
    val nativeLibraryDir: File,
    val wineDir: File,
    val fexDir: File,
    val turnipDir: File,
    val runtimeDir: File,
    val fontsDir: File,
    val prefixRoot: File,
    val logRoot: File,
    val cacheDir: File,
    val extraDllSearchDirs: List<File> = emptyList(),
) {
    internal val homeDir: File get() = requireNotNull(prefixRoot.absoluteFile.parentFile)
    val reportsDir: File get() = File(logRoot.absoluteFile.parentFile, "reports")

    companion object {
        fun default(context: Context): UmeshuRuntimeConfig = forRoot(context, context.filesDir).copy(
            logRoot = File(context.getExternalFilesDir(null) ?: context.filesDir, "logs"),
            cacheDir = context.cacheDir,
        )

        /** Writable data belongs to rootDir. Android supplies executable libraries from the APK. */
        fun forRoot(context: Context, rootDir: File): UmeshuRuntimeConfig = UmeshuRuntimeConfig(
            nativeLibraryDir = File(context.applicationInfo.nativeLibraryDir),
            wineDir = File(rootDir, "wine"),
            fexDir = File(rootDir, "fex"),
            turnipDir = File(rootDir, "turnip"),
            runtimeDir = File(rootDir, "runtime"),
            fontsDir = File(rootDir, "fonts"),
            prefixRoot = File(rootDir, "prefixes"),
            logRoot = File(rootDir, "logs"),
            cacheDir = File(rootDir, "cache"),
        )
    }
}
