// Kotlin is built into the Android Gradle plugin from version 9, so no
// Kotlin plugin is needed here.
plugins {
    id("com.android.application")
}

android {
    namespace = "io.github.kyzenia.yabgu"
    compileSdk = 37
    ndkVersion = "28.2.13676358"   // keep in step with tests/run_engine_tests.sh

    defaultConfig {
        applicationId = "io.github.kyzenia.yabgu"
        minSdk = 24             // Android 7.0
        targetSdk = 37
        versionCode = 3
        versionName = "3.0.3"   // app version; files stay in the frozen v3.0 format

        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation("com.google.android.material:material:1.14.0")
    implementation("androidx.activity:activity:1.13.0")
    implementation("androidx.core:core-ktx:1.19.1")
}
