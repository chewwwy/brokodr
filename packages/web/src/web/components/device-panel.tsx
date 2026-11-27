/**
 * Bro.Kodr — audio device and latency panel.
 *
 * Deliberately explicit: changing the device or buffer size tears the graph down and
 * rebuilds it, so the panel says so rather than pretending the change is free. Buffer
 * choices map onto Chromium's latency hint; the engine reports back what it actually got,
 * which is often not what was asked for.
 */

import { useEffect, useState } from "react";
import type { AudioDeviceInfo } from "../audio/backend";
import { BUFFER_CHOICES, SAMPLE_RATE_CHOICES } from "../audio/engine-client";
import { useEngine, useEngineState } from "../hooks/use-engine";
import { LabeledSelect, Toggle } from "./controls";

function deviceOptions(list: AudioDeviceInfo[], fallback: string) {
  const opts = list.map((d) => ({
    value: d.deviceId,
    label: d.isDefault ? `${d.label} (default)` : d.label,
  }));
  if (!opts.some((o) => o.value === "default")) opts.unshift({ value: "default", label: fallback });
  return opts;
}

export function DevicePanel() {
  const client = useEngine();
  const { devices, settings, status, info, nativeSelected, nativeNote } = useEngineState();
  const [busy, setBusy] = useState(false);
  const [pending, setPending] = useState(false);

  useEffect(() => {
    void client.refreshDevices();
  }, [client]);

  const apply = async (patch: Parameters<typeof client.applySettings>[0]) => {
    setBusy(true);
    if (status !== "running") setPending(true);
    try {
      await client.applySettings(patch);
    } catch {
      // EngineClient publishes graph failures to the top bar.
    } finally {
      setBusy(false);
    }
  };

  const grantLabels = async () => {
    setBusy(true);
    try {
      await client.requestPermission();
    } finally {
      setBusy(false);
    }
  };

  const srMismatch = !nativeSelected && info && info.sampleRate !== settings.sampleRate;
  const stream = info?.nativeStream;
  const nativeInput = devices.inputs.find(d => settings.nativeInputId === "default" ? d.isDefault : d.deviceId === settings.nativeInputId);
  const nativeOutput = devices.outputs.find(d => settings.nativeOutputId === "default" ? d.isDefault : d.deviceId === settings.nativeOutputId);
  const rate = info?.sampleRate ?? (nativeSelected ? nativeOutput?.defaultSampleRate : settings.sampleRate);
  const channels = Array.from({ length: Math.min(nativeInput?.channels ?? 0, 64) }, (_, i) => ({ value: String(i), label: `Channel ${i + 1}` }));
  const channel = (i: number) => String(Math.max(0, Math.min(channels.length - 1, i)));
  const optionsFor = (kind: "inputs" | "outputs", fallback: string) => deviceOptions(devices[kind], fallback);
  const selected = (opts: {value: string}[], id: string) => opts.some(o => o.value === id) ? id : "default";
  const inputs = optionsFor("inputs", "System default input");
  if (nativeSelected) inputs.unshift({ value: "none", label: "No input (render only)" });
  const outputs = optionsFor("outputs", "System default output");
  const locked = busy || status === "starting";
  const latency = (value: number) => value > 0 ? `${value.toFixed(2)} ms` : "—";

  return (
    <div className="flex flex-col gap-2">
      {!devices.labelsAvailable && (
        <button className="vk-btn vk-focus-ring w-full justify-center" onClick={grantLabels} disabled={locked}>
          GRANT MIC ACCESS
        </button>
      )}

      <LabeledSelect
        label="Input device"
        value={selected(inputs, nativeSelected ? settings.nativeInputId : settings.inputDeviceId)}
        onChange={(v) => void apply(nativeSelected ? { nativeInputId: v, nativeInputChannelL: 0, nativeInputChannelR: 1 } : { inputDeviceId: v })}
        options={inputs}
        disabled={locked}
        title="Microphone or interface input the engine captures from"
      />

      <LabeledSelect
        label="Output device"
        value={selected(outputs, nativeSelected ? settings.nativeOutputId : settings.outputDeviceId)}
        onChange={(v) => void apply(nativeSelected ? { nativeOutputId: v } : { outputDeviceId: v })}
        options={outputs}
        disabled={locked}
        title="Where processed audio is monitored."
      />

      <div className="grid grid-cols-2 gap-2">
        {nativeSelected ? <div className="vk-well px-2 py-1"><div className="vk-label">Endpoint rate</div><div className="vk-mono text-[10px]">{nativeOutput?.defaultSampleRate ? `${nativeOutput.defaultSampleRate} Hz` : "Automatic"}</div></div> : <LabeledSelect
          label="Sample rate"
          value={String(settings.sampleRate)}
          onChange={(v) => void apply({ sampleRate: Number(v) })}
          options={SAMPLE_RATE_CHOICES.map((r) => ({ value: String(r), label: `${r / 1000} kHz` }))}
          disabled={locked}
          title="Requested rate. The OS may refuse and keep its own — the top bar shows what you actually got."
        />}
        <LabeledSelect
          label={nativeSelected ? "Requested block" : "Buffer"}
          value={String(settings.bufferFrames)}
          onChange={(v) => void apply({ bufferFrames: Number(v) })}
          options={BUFFER_CHOICES.map((b) => ({ value: String(b), label: rate ? `${b} · ${(b * 1000 / rate).toFixed(1)} ms` : `${b} frames` }))}
          disabled={locked}
          title="Smaller buffers cut latency and raise CPU. If you hear crackles, go up one step."
        />
      </div>

      {srMismatch && (
        <div className="vk-well vk-mono px-2 py-1 text-[10px]" style={{ color: "var(--vk-amber)" }}>
          Device is running at {info!.sampleRate} Hz, not the requested {settings.sampleRate} Hz. Change it in Windows
          Sound settings to match.
        </div>
      )}

      {pending && status !== "running" && (
        <div className="vk-well vk-mono px-2 py-1 text-[10px]" style={{ color: "var(--vk-text-mid)" }}>
          Saved. Applies when you press ENGAGE.
        </div>
      )}

      {nativeSelected ? <div className="flex flex-col gap-[4px]">
        <Toggle on={settings.exclusive} onChange={(v) => { if (!locked) void apply({ exclusive: v }); }}
          label="REQUEST EXCLUSIVE" title="Off by default. WASAPI can fall back to shared mode if exclusive access is denied." />
        {channels.length > 0 && <div className="grid grid-cols-2 gap-2">
          <LabeledSelect label="Input left" options={channels} value={channel(settings.nativeInputChannelL)} disabled={locked}
            onChange={v => void apply({ nativeInputChannelL: Number(v) })} />
          <LabeledSelect label="Input right" options={channels} value={channel(settings.nativeInputChannelR)} disabled={locked}
            onChange={v => void apply({ nativeInputChannelR: Number(v) })} />
        </div>}
      </div> : <div className="flex flex-col gap-[4px]">
        <div className="vk-label">Browser pre-processing</div>
        <Toggle
          on={settings.echoCancellation}
          onChange={(v) => void apply({ echoCancellation: v })}
          label="ECHO CANCEL"
          title="Leave off. Chromium's AEC mangles the signal before our chain ever sees it."
        />
        <Toggle
          on={settings.noiseSuppression}
          onChange={(v) => void apply({ noiseSuppression: v })}
          label="NOISE SUPPRESS"
          title="Leave off unless your room is bad — it pumps and eats sibilance."
        />
        <Toggle
          on={settings.autoGainControl}
          onChange={(v) => void apply({ autoGainControl: v })}
          label="AUTO GAIN"
          title="Leave off. It fights the compressor."
        />
      </div>}

      <div className="vk-well px-2 py-[6px]">
        <div className="vk-label mb-1">Backend</div>
        <div className="vk-mono text-[10px]" style={{ color: "var(--vk-text-mid)", lineHeight: 1.5 }}>
          {nativeNote}
          {stream && <>
            <div>{stream.driver === "offline" ? "Offline (completed)" : stream.driver === "wasapi-exclusive" ? "WASAPI exclusive" : "WASAPI shared"} · {stream.sampleRate} Hz</div>
            <div>Period {stream.periodFrames || "—"} · Buffer {stream.bufferFrames || "—"} · DSP block {stream.blockFrames} frames</div>
            <div>Measured round trip: {stream.roundTripMs > 0 ? latency(stream.roundTripMs) : "not measured"}</div>
            <div>Estimated round trip: {latency(stream.estimatedRoundTripMs)}</div>
            {stream.exclusiveDenied && <div>Exclusive denied; using shared mode.</div>}
            {stream.note && <div>{stream.note}</div>}
          </>}
        </div>
      </div>

      <button
        className="vk-btn vk-focus-ring w-full justify-center"
        onClick={() => void client.refreshDevices()}
        disabled={locked}
      >
        RESCAN DEVICES
      </button>
    </div>
  );
}
