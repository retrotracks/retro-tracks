plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

// ScreenScraper gives every app a key of its own, which is not in this repository: a file "screenscraper.key" beside this
// project's README (or -Pscreenscraper=its place) with the lines "devid=..." and "devpassword=...". An app built without one
// has no Scrape page. (It is mixed up a little, so that it doesn't stand in the app as plain text.)
val ssKey = rootProject.file((findProperty("screenscraper") as String?) ?: "screenscraper.key").takeIf { it.isFile }?.readLines().orEmpty()
    .mapNotNull { l -> l.split('=', limit = 2).takeIf { it.size == 2 }?.let { it[0].trim() to it[1].trim() } }.toMap()
val ssMixed = if (ssKey["devid"].isNullOrEmpty() || ssKey["devpassword"].isNullOrEmpty()) "" else
    (ssKey["devid"] + "\n" + ssKey["devpassword"]).toByteArray().mapIndexed { i, b -> "%02x".format((b.toInt() and 0xFF) xor ((0x5A + i * 7) and 0xFF)) }.joinToString("")

android {
    namespace = "app.retrotracks"
    compileSdk = 36
    ndkVersion = "28.2.13676358"  // strips the reader's library

    defaultConfig {
        applicationId = "app.retrotracks"
        minSdk = 30
        targetSdk = 36
        versionCode = 16
        versionName = "0.8.2"
        manifestPlaceholders["label"] = "@string/app_name"
        manifestPlaceholders["cleartext"] = false
        // (-Pabi=arm64-v8a: for phones only, half the size.)
        buildConfigField("String", "SCREENSCRAPER", "\"$ssMixed\"")
        ndk { abiFilters += ((findProperty("abi") as String?) ?: "arm64-v8a,x86_64").split(",") }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            // Left unsigned: a published one is signed with the project's own key, which is never in this repository.
            // (-Pdebugkey: signed with this computer's debug key, for trying it out.)
            signingConfig = if (hasProperty("debugkey")) signingConfigs.getByName("debug") else null
            // (It is installed beside the released one, not in its place.)
            if (hasProperty("debugkey")) applicationIdSuffix = ".test"
            manifestPlaceholders["label"] = if (hasProperty("debugkey")) "Retro Tracks Test" else "@string/app_name"
            // (-Ptrial: may be looked into, and may ask a server on this computer. Never for others.)
            isDebuggable = hasProperty("trial")
            manifestPlaceholders["cleartext"] = hasProperty("trial")
        }
    }

    buildFeatures { compose = true; buildConfig = true }
    // (The app is downloaded as it is, from its page: a third smaller this way.)
    packaging { jniLibs { useLegacyPackaging = true }; dex { useLegacyPackaging = true } }
    // (Calls that are newer than the oldest Android the app runs on are errors: ./gradlew :app:lintRelease)
    lint { abortOnError = false; checkReleaseBuilds = false; checkOnly += "NewApi" }
}

kotlin { jvmToolchain(21) }

dependencies {
    implementation(project(":music"))
    implementation(platform("androidx.compose:compose-bom:2025.08.00"))
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-core")
    implementation("androidx.activity:activity-compose:1.10.1")
    implementation("androidx.core:core-ktx:1.15.0")
    implementation("io.coil-kt:coil-compose:2.7.0")
    implementation("io.coil-kt:coil-svg:2.7.0")
    testImplementation("junit:junit:4.13.2")
}
