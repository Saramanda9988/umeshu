buildscript {
    val kotlinVersion = "2.4.20"
    repositories {
        google()
        mavenCentral()
    }

    dependencies {
        classpath("com.android.tools.build:gradle:9.3.1")
        classpath("org.jetbrains.kotlin:kotlin-gradle-plugin:$kotlinVersion")
    }
}

plugins {
    id("com.android.library")
}

group = "io.umeshu.flutter"
version = "0.1.0"

val umeshuMavenRepo = System.getenv("UMESHU_MAVEN_REPO")?.takeIf { it.isNotBlank() }

fun resolveUmeshuVersion(): String {
    System.getenv("UMESHU_VERSION")?.takeIf { it.isNotBlank() }?.let { return it }
    if (umeshuMavenRepo != null) {
        val metadata = file("$umeshuMavenRepo/io/umeshu/umeshu-runtime/maven-metadata.xml")
        if (metadata.isFile) {
            val xml = metadata.readText()
            val match = Regex("<(?:release|latest)>([^<]+)</(?:release|latest)>").find(xml)
            if (match != null) return match.groupValues[1].trim()
        }
    }
    return "0.1.0"
}

val umeshuVersion = resolveUmeshuVersion()

repositories {
    mavenLocal()
    umeshuMavenRepo?.let { repo ->
        maven { url = uri(repo) }
    }
    google()
    mavenCentral()
}

android {
    namespace = "io.umeshu.flutter"

    compileSdk = 36

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    sourceSets {
        getByName("main") {
            java.srcDirs("src/main/kotlin")
        }
    }

    defaultConfig {
        minSdk = 33
    }
}

kotlin {
    compilerOptions {
        jvmTarget = org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17
    }
}

dependencies {
    implementation("io.umeshu:umeshu-runtime:$umeshuVersion")
    implementation("io.umeshu:umeshu-wine-native:$umeshuVersion")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")
}
