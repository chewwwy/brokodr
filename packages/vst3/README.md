# Bro.Kodr VST3 — WebView2 rack preview (0.5.0)

All 22 shared C DSP modules run in a stereo, float32 VST3 insert. The Windows x64 build opens a compact React rack in WebView2. It uses the same parameter definitions and knob controls as the app, with a signal-order strip and a control panel for the selected module. Other builds use the DAW’s generic parameter view.

- One slot per module. New instances start with EQ enabled and all other modules off. Use each module's **Enabled**, **Mix**, and **Order** controls; lower order values run first and ties follow registry order. Host bypass returns delay-aligned dry audio.
- The processor and controller class IDs and the original EQ parameter IDs are unchanged. `rack-params.inc` is generated from the web schema and the append-only C effect registry. Banks are 256 IDs wide: schema positions start at 0, and **Mix**, **Order**, and **Enabled** occupy 253–255. Disabled features keep their IDs reserved; do not renumber them. Global bypass is ID 0.
- DAW projects saved in earlier previews load via the original `BKV1` and `BKV2` formats. New saves use Bro.Kodr preset JSON with an extension for exact VST3 parameter values. **Projects saved with 0.4.0 or 0.5.0 won't recall in 0.3.1 or older.** The state format, parameter IDs and DSP are unchanged from 0.4.0. Back up important sets before upgrading.
- Vocoder and Talk Box use internal carriers only. Delay and Glitch BPM are manual. The plug-in window does not show the app’s live scopes, meters, or spectrum displays.

## WebView2 and Classic view

The plug-in UI runs offline from the bundle. It uses Microsoft’s **Evergreen WebView2 Runtime** (the ZIP includes the loader, not the runtime). If the runtime is missing or the UI fails to start, the Windows native editor remains available. To enable the new view, [install or update Evergreen](https://developer.microsoft.com/microsoft-edge/webview2/#download-section), then restart the DAW. Choose **Classic view** to switch back for the current window, or set `BROKODR_NATIVE_EDITOR=1` before starting the DAW to force the native view. Restart the DAW before replacing the plug-in files: WebView2 callback code stays loaded until the DAW process exits, even when all editor windows are closed.

## Shared `.vkpreset` files

In the Windows rack window, choose **Load preset…** or **Save preset…**. The companion app can open the exported `.vkpreset` in its preset importer. Saved files include the module order, mix, bypass, and settings for all modules, including disabled ones. Loading a preset replaces the whole rack; modules that aren't in it are disabled.

Import a single preset, not a bank. The VST3 can't reproduce duplicate effects (including some app factory presets), external Talk Box/Vocoder carriers, or non-default app I/O other than rack bypass. It rejects those files without changing the rack rather than silently dropping settings. Use the VST3 save button for portable presets, and save your Live set normally for automation and exact recall.

## Latency

The preview always reports a fixed delay at a given sample rate: 4,096 samples for Pitch/Formant, up to 10 ms for Compressor lookahead, plus the Limiter’s 1.5 ms delay. That’s **4,603 samples (~104 ms) at 44.1 kHz** and **4,648 samples (~97 ms) at 48 kHz**. The DAW should compensate playback. Use this preview on recorded audio, not for low-latency live monitoring; the delay is present even with the modules disabled.

Each of these three slots keeps its dry and wet paths aligned. The host bypass uses the same total delay. When Pitch Quality or Compressor Lookahead changes during playback, the slot briefly uses its aligned dry signal while the new wet path fills and fades in. Live order changes are not crossfaded.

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

On Windows x64, from an x64 Visual Studio Developer PowerShell with Ninja, first build the offline UI and extract the pinned WebView2 SDK (see `.github/workflows/vst3-preview.yml` for the checksum). Omit both `BROKODR_WEBVIEW*` options for a native-only build in a fresh build directory.

```powershell
bun install --frozen-lockfile --filter '@template/web'
bun run --cwd packages/web vite build --config vite.vst3.config.ts
Invoke-WebRequest 'https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.2903.40/microsoft.web.webview2.1.0.2903.40.nupkg' -OutFile webview2.zip
Expand-Archive webview2.zip -DestinationPath webview2-sdk
cmake -S packages/vst3 -B ../brokodr-vst3 -G 'Ninja Multi-Config' -DCMAKE_CONFIGURATION_TYPES=Release "-DVST3_SDK_ROOT=$PWD/../vst3sdk" -DSMTG_CREATE_BUNDLE_FOR_WINDOWS=ON "-DBROKODR_WEBVIEW2_SDK=$PWD/webview2-sdk" "-DBROKODR_WEBVIEW_DIST=$PWD/packages/web/dist-vst3"
cmake --build ../brokodr-vst3 --config Release --parallel
ctest --test-dir ../brokodr-vst3 -C Release --output-on-failure
```

The complete bundle is `VST3/Release/Bro.Kodr.vst3` inside the build directory. CTest runs the Steinberg validator and loads the built binary in a test host. The test host exercises all 22 modules and checks stereo C-chain render parity, irregular block sizes, offset EQ/bypass automation, rack order and mix, legacy EQ state, and fresh-instance rack recall. Stereo impulse tests verify reported delay at 44.1, 48 and 96 kHz, all pitch quality levels, wet/dry mix, master bypass, and live latency-control edits. On Windows the test host also opens the HWND editor, walks all parameter pages, exercises dropdowns and slider gestures, checks host-driven updates, and closes/reopens the editor. With Evergreen installed, run `brokodr_vst3_smoke.exe <path-to-Bro.Kodr.vst3> --webview` on Windows to check WebView2 startup and close/reopen. These checks are separate from testing in a DAW.

## Windows DAW smoke test

1. Save a copy of the project and close the DAW. Replace the old `Bro.Kodr.vst3` in `C:\Program Files\Common Files\VST3` with the **whole** new `Bro.Kodr.vst3` folder from the ZIP. Keep only one installed version, then rescan.
2. Insert **Bro.Kodr** on a stereo track with recorded audio and open its plug-in window (the **wrench** in Ableton Live). Select **Pitch / Formant** in the signal path, enable it, and move **Pitch** a few semitones. Try **Limiter** (enable and lower **Ceiling**) and **Compressor** (enable and raise **Lookahead**). Use the arrows to change module order. In Classic view use the **Module** dropdown and **Previous** / **Next** for modules with multiple pages.
   - Live starts with an empty device panel because the plug-in has more than 64 parameters. To make a control appear in that panel, click **Configure** on the Live device, then change the control in the Bro.Kodr window. You can use the window normally without enabling Configure.
3. With delay compensation enabled, toggle host bypass. The tone should change but the track should stay in time. Save, reopen, and check that enable, mix, and effect values are still there.
4. Save a `.vkpreset`, change a module setting, then load the file and check that the setting is restored. Import that file into the companion app, or export one compatible preset from the app and load it in Live.
