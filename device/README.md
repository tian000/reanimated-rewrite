# Device Harness (`device/`)

React Native **0.88.1** Fabric app (`device/app`) running:
- Upstream ReJest suites (`worklets` + `reanimated`, with `WORKLETS_BUNDLE_MODE=1` toggle) from `third_party/reanimated/apps/common-app`
- Outside-in device regression gates (`docs/GATES.md`)
- Release benchmarks (`docs/PROTOCOL.md`)

## Development Workflow: Virtual Android Device First

Use the Android emulator (e.g. `Phantom_API_36`) for all day-to-day development and suite/gate iteration. Reserve physical phones for final Release gate & benchmark validation (always pass `--serial <emulator-serial>` so a plugged-in phone is never touched).

```bash
export PATH="$HOME/Library/Android/sdk/platform-tools:$PATH"

# 1. Start or detect the virtual Android emulator
SERIAL=$(node device/scripts/emulator.mjs --avd Phantom_API_36)
echo "Using virtual device: $SERIAL"

# 2. Switch implementation (use --no-pod when iterating on Android only)
node device/scripts/use-impl.mjs baseline --no-pod   # or: rewrite --no-pod

# 3. Start Metro (add WORKLETS_BUNDLE_MODE=1 for Bundle Mode)
(cd device/app && WORKLETS_BUNDLE_MODE=1 npx react-native start --reset-cache --port 8081)

# 4. Build & install Debug APK on the emulator
(cd device/app/android && ./gradlew assembleDebug -PreactNativeArchitectures=arm64-v8a)
adb -s "$SERIAL" install -r device/app/android/app/build/outputs/apk/debug/app-debug.apk
adb -s "$SERIAL" reverse tcp:8081 tcp:8081

# 5. Run upstream suites (set device/app/runtime-tests.config.json to {"library":"worklets"} or {"library":"reanimated"})
node device/scripts/run-suites.mjs --platform android --serial "$SERIAL" --library worklets --impl baseline
node device/scripts/run-suites.mjs --platform android --serial "$SERIAL" --library reanimated --impl baseline

# 6. Run device gates or benchmarks (Release APK, config library = "gates" or "bench")
(cd device/app/android && ./gradlew assembleRelease -PreactNativeArchitectures=arm64-v8a)
adb -s "$SERIAL" install -r device/app/android/app/build/outputs/apk/release/app-release.apk
node device/scripts/run-gates.mjs --platform android --serial "$SERIAL" --impl baseline --launches 2
node device/scripts/run-bench.mjs --platform android --serial "$SERIAL" --impl baseline --launches 3
```

## Final Validation: Physical Phone

Once all desktop gates, DST, and emulator suites/gates are green, pass the physical phone's serial (`adb devices`) to `run-gates.mjs` and `run-bench.mjs` on Release builds per `docs/PROTOCOL.md`.
