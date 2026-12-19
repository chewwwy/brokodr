# Bro.Kodr VST3 — Stage 1 rack integration

This development checkpoint wraps 20 of the 22 shared C DSP modules in a stereo, float32 VST3 insert. There is no custom editor; the controls are exposed to the DAW's generic parameter view and automation lanes. It is not the full-rack Windows test build.

- One slot per admitted module. New instances start with EQ enabled and all other modules off. Use each module's **Enabled**, **Mix**, and **Order** controls; lower order values run first and ties follow registry order. Host bypass returns dry audio.
- The processor and controller class IDs and the original EQ parameter IDs are unchanged. `rack-params.inc` is generated from the web schema and the append-only C effect registry. Banks are 256 IDs wide: schema positions start at 0, and **Mix**, **Order**, and **Enabled** occupy 253–255. Disabled features keep their IDs reserved; do not renumber them. Global bypass is ID 0.
- DAW project state uses `BKV2` binary ID/value pairs. The earlier `BKV1` EQ-only state loads with the other rack modules off. Standalone app preset JSON is not supported yet.
- Pitch/Formant, Limiter, and Compressor lookahead are deferred until host delay compensation and aligned bypass/wet/dry paths are implemented. Vocoder and Talk Box use internal carriers only. Delay and Glitch BPM are manual. WebView2 is a later milestone.

## Build and test

Requires CMake 3.25+, a C++17 compiler, and Git. The upstream SDK is [Steinberg VST3 3.8.0](https://github.com/steinbergmedia/vst3sdk/tree/v3.8.0_build_66), commit `9fad9770f2ae8542ab1a548a68c1ad1ac690abe0` (MIT). From the repo root:

```sh
git clone --depth 1 --branch v3.8.0_build_66 --recurse-submodules --shallow-submodules https://github.com/steinbergmedia/vst3sdk.git ../vst3sdk
bun scripts/gen-vst3-params.mjs --check
```

On Linux:

```sh
cmake -S packages/vst3 -B /tmp/brokodr-vst3 -DVST3_SDK_ROOT="$(pwd)/../vst3sdk" -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/brokodr-vst3 --parallel
ctest --test-dir /tmp/brokodr-vst3 -C Release --output-on-failure
```

On Windows x64, from an x64 Visual Studio Developer PowerShell with Ninja:

```powershell
cmake -S packages/vst3 -B ../brokodr-vst3 -G 'Ninja Multi-Config' -DCMAKE_CONFIGURATION_TYPES=Release "-DVST3_SDK_ROOT=$PWD/../vst3sdk" -DSMTG_CREATE_BUNDLE_FOR_WINDOWS=ON
cmake --build ../brokodr-vst3 --config Release --parallel
ctest --test-dir ../brokodr-vst3 -C Release --output-on-failure
```

The complete bundle is `VST3/Release/Bro.Kodr.vst3` inside the build directory. CTest runs the Steinberg validator and loads the built binary in a test host. The test host exercises each admitted module and checks stereo C-chain render parity, irregular block sizes, offset EQ/bypass automation, rack order and mix, legacy EQ state, and fresh-instance rack recall. This is separate from testing in a native Windows DAW.
