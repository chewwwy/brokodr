{
  "targets": [
    {
      "target_name": "brokodr_dsp",
      "type": "static_library",
      "win_delay_load_hook": "false",
      "include_dirs": ["../include"],
      "defines": ["_CRT_SECURE_NO_WARNINGS"],
      "sources": [
        "../src/dsp/beat-classify.c",
        "../src/dsp/biquad.c",
        "../src/dsp/chain.c",
        "../src/dsp/character.c",
        "../src/dsp/clock.c",
        "../src/dsp/delay-line.c",
        "../src/dsp/drive.c",
        "../src/dsp/drum-rack.c",
        "../src/dsp/drum-synth.c",
        "../src/dsp/drum-voice.c",
        "../src/dsp/dynamics.c",
        "../src/dsp/effect-registry.c",
        "../src/dsp/engine.c",
        "../src/dsp/eq.c",
        "../src/dsp/fft.c",
        "../src/dsp/file-player.c",
        "../src/dsp/looper.c",
        "../src/dsp/modulation.c",
        "../src/dsp/onset.c",
        "../src/dsp/spectral.c",
        "../src/dsp/talkbox.c",
        "../src/dsp/time-fx.c",
        "../src/dsp/utils.c",
        "../src/dsp/vocoder.c",
      ],
      # Electron's common.gypi inherits -std:c++17 for every target, including C.
      "msvs_settings": {
        "VCCLCompilerTool": {
          "AdditionalOptions!": ["/Zc:__cplusplus", "-std:c++17"],
          "AdditionalOptions": ["/std:c11", "/fp:precise"]
        }
      }
    },
    {
      "target_name": "brokodr",
      "win_delay_load_hook": "true",
      "dependencies": ["brokodr_dsp"],
      "include_dirs": ["../include"],
      "defines": ["NAPI_VERSION=8", "_CRT_SECURE_NO_WARNINGS", "NOMINMAX"],
      "sources": ["addon.cc", "../src/host.cc", "../src/wav.cc", "../src/offline-device.cc", "../src/wasapi-device.cc"],
      "libraries": ["ole32.lib", "avrt.lib", "uuid.lib", "oleaut32.lib", "ksuser.lib"],
      "msvs_settings": { "VCCLCompilerTool": { "ExceptionHandling": 1, "AdditionalOptions": ["/fp:precise"] } }
    }
  ]
}
