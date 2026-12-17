# Desktop Harness & Deterministic Simulation Testing (`host/`)

Fast C++20 desktop verification loop (Release, ASan+UBSan, TSan) with zero simulator overhead.

```bash
export PATH=$HOME/Library/Android/sdk/cmake/3.22.1/bin:$PATH
(cd host && cmake --preset release && cmake --build --preset release && ./build/release/reanimated-dst --seed 1 --steps 100000)
(cd host && cmake --preset asan    && cmake --build --preset asan    && ./build/asan/reanimated-dst --seed 1 --steps 50000)
(cd host && cmake --preset tsan    && cmake --build --preset tsan    && ./build/tsan/reanimated-dst --seed 1 --steps 50000)
```

Sanitizer presets use Homebrew LLVM (`clang++` ≥ 23) with Apple `ar`/`ranlib` because Xcode ≤ 26.3 sanitizer runtimes break on macOS 26.4+.
