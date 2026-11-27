// The only native-audio IPC surface. No filesystem paths, module names or raw IPC channels.
export type NativeDriver = "offline" | "wasapi-shared" | "wasapi-exclusive";
export interface NativeEndpoint {
  id: string; name: string; inputChannels: number; outputChannels: number;
  defaultSampleRate: number; isDefault: boolean;
}
export interface NativeStream {
  open: boolean; driver: NativeDriver; sampleRate: number; blockFrames: number;
  periodFrames: number; bufferFrames: number; roundTripMs: number; estimatedRoundTripMs: number;
  inputName: string; outputName: string; format: string; exclusiveDenied: boolean; note: string;
  inputStarted: boolean;
}
export interface NativeProbe {
  driver: NativeDriver | null; reason: string; effectTypes: string[];
}
export type NativeEdit =
  | ["command", number, number, number, number, number, number]
  | ["post", number, number, number, number, number, number, number, number]
  | ["fx", number, number, number, number, number | null, number[], number[], number | null, number]
  | ["pad", number, number, Float32Array, number]
  | ["file", Float32Array, Float32Array | null, number];
export interface NativeConfig {
  inputId: string; outputId: string; blockFrames: number; exclusive: boolean;
  inputChannelL: number; inputChannelR: number;
}
export interface NativeRequests {
  probe: [undefined, NativeProbe];
  devices: [undefined, NativeEndpoint[]];
  prepare: [NativeConfig, { session: number; sampleRate: number; recordFrames: number }];
  edit: [{ session: number; edits: NativeEdit[] }, undefined];
  open: [{ session: number }, NativeStream];
  snapshot: [{ session: number; scopeFrames: number }, { meters: Float64Array | null; input: Float32Array; output: Float32Array; scopeWriteIndex: number; status: NativeStream }];
  record: [{ session: number; from: number }, { frames: number; from: number; total: number; lost: number; wet: Float32Array; dry: Float32Array }];
  pullBegin: [{ session: number; args: [number, number, number, number, number, number] }, boolean];
  pullPoll: [{ session: number }, { count: number; values: Float64Array | null; meta: Float64Array } | null];
  destroy: [{ session: number }, undefined];
}
export type NativeAudioBridge = <K extends keyof NativeRequests>(kind: K, payload: NativeRequests[K][0]) => Promise<NativeRequests[K][1]>;
