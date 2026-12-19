# Bro.Kodr VST3 — EQ preview

The first Phase 5c checkpoint. This is a stereo, float32 insert effect using the existing C EQ and chain, with zero reported latency. The DAW owns the audio device. There is no custom editor: use the host's generic parameter view or automation lanes.

Only the EQ and master bypass are exposed (19 parameters total). The other rack modules, app preset JSON and WebView2 editor are not included. The preview stores a versioned binary state in the DAW project, not an app preset. Host bypass is ID 0; EQ parameter IDs are 256 plus their append-only schema indexes. The `eq-params.inc` generator reads the web schema; do not renumber these IDs or change the processor/controller class IDs.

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

The complete bundle is `VST3/Release/Bro.Kodr.vst3` inside the build directory. CTest runs the Steinberg validator and loads the built binary in a test host. The host checks stereo rendering against the bare C chain, including irregular block sizes, offset EQ/bypass automation, and saved state. This is separate from testing a native Windows DAW.

## Windows DAW smoke test

1. Extract the ZIP. Copy the **whole** `Bro.Kodr.vst3` folder to `C:\Program Files\Common Files\VST3`. No standalone app update, hardware routing change or WASAPI setting is needed.
2. Rescan VST3s and add **Bro.Kodr** as an audio effect on a stereo track with audio playing. Open the generic controls or pick a parameter from the DAW's automation list. There is no custom window yet.
3. Sweep **Band 1 Gain** or **High Pass HP Freq**, then toggle bypass to check that it returns to dry audio. Save and reopen the session and confirm the values are restored.
