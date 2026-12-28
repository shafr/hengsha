# Android Companion App (`TagAP`)

Multi-module Kotlin + Jetpack Compose Android app (`v0.1.6`) for controlling a **TagAP** BLE coordinator and updating unmodified Hanshow Nebular 350R-N tags.

## Modules
- `:app` — Jetpack Compose UI, BLE GATT client (`TagApBleClient`), NFC reader-mode tap-to-wake & tap-to-select, BWR image/text/QR composer, and BLE/RF OTA uploader.
- `:core:protocol` — Pure-Kotlin TagAP binary framing, CRC-16, OSD/GZIP encoder, OTA manifest builder, and unit tests.

## Build & Test

```sh
cd android
./gradlew :core:protocol:test
./gradlew :app:assembleDebug
```

Debug APK output: `android/app/build/outputs/apk/debug/app-debug.apk`.
