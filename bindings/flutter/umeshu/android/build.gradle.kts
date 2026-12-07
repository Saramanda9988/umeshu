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

repositories {
    mavenLocal()
    System.getenv("UMESHU_MAVEN_REPO")?.takeIf { it.isNotBlank() }?.let { repo ->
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
    implementation("io.umeshu:umeshu-runtime:0.1.0")
    implementation("io.umeshu:umeshu-wine-native:0.1.0")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")
}
