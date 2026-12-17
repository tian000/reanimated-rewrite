# Baseline Compatibility Results

Pinned upstream baseline (`docs/UPSTREAM-PIN.md`): `react-native-worklets@0.14.0` + `react-native-reanimated@4.8.0`, React Native `0.88.1`, Hermes, New Architecture (Fabric).

## Non-Bundle Mode Baseline (recorded on RN 0.88.1)

| Platform | Library | Passed | Failed | Skipped |
| --- | --- | ---: | ---: | ---: |
| iOS 18.2 simulator | Worklets | 897 | 0 | 14 |
| iOS 18.2 simulator | Reanimated | 320 | 0 | 0 |
| Android API 35 emulator | Worklets | 901 | 0 | 10 |
| Android API 35 emulator | Reanimated | 320 | 0 | 0 |

## Bundle Mode Target (first-class from day 1)

With Bundle Mode enabled (`WORKLETS_BUNDLE_MODE=1`), the Bundle-Mode-only Worklets tests that were skipped above must **run and pass** with zero failures, alongside all 320 Reanimated tests. Record the exact Bundle Mode baseline counts on iOS and Android once `device/app` is built with Bundle Mode enabled.
