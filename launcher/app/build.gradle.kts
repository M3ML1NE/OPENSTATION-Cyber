import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val keystorePropsFile = rootProject.file("keystore.properties")
val keystoreProps = Properties()
if (keystorePropsFile.exists()) {
    keystorePropsFile.inputStream().use { keystoreProps.load(it) }
}

android {
    namespace = "com.openstation.launcher"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.openstation.launcher"
        minSdk = 26
        targetSdk = 28
        versionCode = 103
        versionName = "2.0.12"
    }

    buildFeatures {
        buildConfig = true
    }

    signingConfigs {
        create("releaseOptional") {
            val ksPath = System.getenv("OPENSTATION_KEYSTORE_PATH")
                ?: keystoreProps.getProperty("storeFile")
            val ksFile = if (!ksPath.isNullOrBlank()) rootProject.file(ksPath) else null
            if (ksFile != null && ksFile.exists()) {
                storeFile = ksFile
                storePassword = System.getenv("OPENSTATION_KEYSTORE_PASS")
                    ?: keystoreProps.getProperty("storePassword")
                keyAlias = System.getenv("OPENSTATION_KEY_ALIAS")
                    ?: keystoreProps.getProperty("keyAlias")
                keyPassword = System.getenv("OPENSTATION_KEY_PASS")
                    ?: keystoreProps.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            val relCfg = signingConfigs.getByName("releaseOptional")
            signingConfig = if (relCfg.storeFile != null) {
                relCfg
            } else {
                signingConfigs.getByName("debug")
            }
        }
    }

    lint {
        abortOnError = false
        checkReleaseBuilds = true
        disable += "ExpiredTargetSdkVersion"
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    testOptions {
        unitTests.isReturnDefaultValues = true
    }
}

dependencies {
    testImplementation("junit:junit:4.13.2")
}
