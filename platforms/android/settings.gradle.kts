pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        mavenCentral()
    }
}

rootProject.name = "umeshu-android"
include(":umeshu", ":mobile")
project(":mobile").projectDir = file("../../apps/mobile")
include(":plugin-android")
project(":plugin-android").projectDir = file("../../apps/plugin-android")
