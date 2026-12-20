import { useEffect, useState } from 'react';
import { createRoot } from 'react-dom/client';
import { CATEGORY_LABELS, EFFECTS, normToValue, valueToNorm, type ParamDef } from '../audio/param-schema';
import { Knob, SelectControl, Toggle } from '../components/controls';
import { banks } from './registry';
import '../styles.css';
import './editor.css';

const mixKey = 253, orderKey = 254, enabledKey = 255;
const modules = Object.keys(banks);
const pct: ParamDef = { key: 'mix', label: 'Dry / Wet', kind: 'knob', min: 0, max: 100, def: 100, unit: '%', decimals: 1 };
type Outgoing =
  | { op: 'ready' | 'shown' | 'load' | 'save' | 'native' }
  | { op: 'begin' | 'end'; id: number }
  | { op: 'set'; id: number; value: number }
  | { op: 'order'; values: [number, number][] };
type Bridge = {
  addEventListener(type: 'message', listener: (e: MessageEvent) => void): void;
  removeEventListener(type: 'message', listener: (e: MessageEvent) => void): void;
  postMessage(message: Outgoing): void;
};
const bridge = (window as Window & { chrome?: { webview?: Bridge } }).chrome?.webview;
const send = (packet: Outgoing) => bridge?.postMessage(packet);
type Values = Record<number, number>;

export function Rack() {
  const [values, setValues] = useState<Values>();
  const [selected, select] = useState('eq');
  const [release, setRelease] = useState('');
  const hasState = values !== undefined;
  useEffect(() => {
    const receive = ({ data }: MessageEvent) => {
      if (data?.op !== 'state' || !data.values || typeof data.values !== 'object') return;
      setValues(data.values);
      if (typeof data.version === 'string') setRelease(data.version);
    };
    bridge?.addEventListener('message', receive);
    send({ op: 'ready' });
    return () => bridge?.removeEventListener('message', receive);
  }, []);
  useEffect(() => { if (hasState) send({ op: 'shown' }); }, [hasState]);

  if (!values) return <div className="vst3-wait" role="status">{bridge ? 'Connecting to the DAW…' : 'Open this rack from your DAW.'}</div>;
  const current = values;
  const base = banks[selected].base;
  const fx = EFFECTS[selected];
  const get = (id: number) => current[id] ?? 0;
  const write = (id: number, value: number) => {
    const n = Math.min(1, Math.max(0, value));
    setValues((previous) => ({ ...previous, [id]: n }));
    send({ op: 'set', id, value: n });
  };
  const rank = (type: string) => Math.round(get(banks[type].base + orderKey) * 255);
  const chain = [...modules].sort((a, b) => rank(a) - rank(b));
  const position = chain.indexOf(selected);
  const active = chain.filter((type) => get(banks[type].base + enabledKey) >= .5).length;
  const bypass = get(0) >= .5;
  const armed = get(base + enabledKey) >= .5;
  const groupMap = new Map<string, ParamDef[]>();
  for (const param of fx.params) {
    if (banks[selected].params[param.key] === undefined) continue;
    const group = param.group ?? 'Parameters';
    const list = groupMap.get(group) ?? [];
    groupMap.set(group, [...list, param]);
  }

  function move(delta: number) {
    const target = position + delta;
    if (target < 0 || target >= chain.length) return;
    const ranks = chain.map(rank);
    [chain[target], chain[position]] = [chain[position], chain[target]];
    const distinct = new Set(ranks).size === chain.length;
    const updates: [number, number][] = chain.flatMap((type, index) => {
      const id = banks[type].base + orderKey;
      const value = (distinct ? ranks[index] : index) / 255;
      return value === get(id) ? [] : [[id, value]];
    });
    setValues((previous) => ({ ...previous, ...Object.fromEntries(updates) }));
    send({ op: 'order', values: updates });
  }

  const gesture = (id: number) => ({ onGestureStart: () => send({ op: 'begin', id }), onGestureEnd: () => send({ op: 'end', id }) });
  return (
    <main className="vst3-rack">
      <header className="vst3-header">
        <div className="vst3-lockup"><strong>Bro<span>.</span>Kodr</strong><div className="vk-label">EFFECT RACK / VST3</div></div>
        <div className="vst3-actions">
          <button className="vk-btn vk-focus-ring" onClick={() => send({ op: 'load' })}>Load preset…</button>
          <button className="vk-btn vk-focus-ring" onClick={() => send({ op: 'save' })}>Save preset…</button>
          <button className="vk-btn vk-focus-ring vst3-native" onClick={() => send({ op: 'native' })} title="Switch to the native rack for this window">Classic view</button>
        </div>
      </header>
      <section className="vst3-signal" aria-label="Signal path">
        <div className="vst3-signal-label"><span className="vk-label">SIGNAL PATH</span><span className="vk-mono">{active} / {chain.length} active</span></div>
        <div className="vst3-rail" aria-label="Rack modules in signal order">
          <span className="vst3-io">IN</span>
          {chain.map((type, index) => {
            const enabled = get(banks[type].base + enabledKey) >= .5;
            const label = EFFECTS[type];
            return <button key={type} type="button" className="vst3-slot vk-focus-ring" aria-pressed={type === selected}
              aria-label={`${label.name}${enabled ? ', enabled' : ', disabled'}`} data-selected={type === selected} data-enabled={enabled}
              title={label.name} onClick={() => select(type)}>
              <span className="vk-mono">{String(index + 1).padStart(2, '0')} <i className="vk-led" data-on={enabled} /></span>
              <strong>{label.short}</strong>
            </button>;
          })}
          <span className="vst3-io">OUT</span>
        </div>
      </section>
      <section className="vst3-inspector vk-panel" aria-label={`${fx.name} controls`}>
        <div className="vst3-module-head">
          <div className="vst3-module-name"><span className="vk-label">{CATEGORY_LABELS[fx.category]} / {String(position + 1).padStart(2, '0')}</span><h1>{fx.name}</h1><p>{fx.blurb}</p></div>
          <div className="vst3-module-tools">
            <div className="vst3-toggle"><Toggle label={armed ? 'Enabled' : 'Disabled'} on={armed} onChange={(on) => write(base + enabledKey, Number(on))} /></div>
            <div className="vst3-reorder"><span className="vk-label">ORDER</span><div>
              <button className="vk-btn vk-focus-ring" aria-label="Move module earlier" disabled={position === 0} onClick={() => move(-1)}>←</button>
              <button className="vk-btn vk-focus-ring" aria-label="Move module later" disabled={position === chain.length - 1} onClick={() => move(1)}>→</button>
            </div></div>
            <Knob key={base} def={{ ...pct, def: fx.defaultMix * 100 }} value={get(base + mixKey) * 100} size={37} onChange={(v) => write(base + mixKey, v / 100)} {...gesture(base + mixKey)} />
          </div>
        </div>
        <div className="vst3-fields" key={selected}>
          {[...groupMap].map(([group, defs]) => <fieldset className="vst3-group" key={group}><legend className="vk-label">{group}</legend><div>
            {defs.map((def) => {
              const id = banks[selected].params[def.key]!;
              const value = normToValue(def, get(id));
              const update = (v: number) => write(id, valueToNorm(def, v));
              return def.kind === 'select' ? <div className="vst3-select" key={id}><SelectControl def={def} value={value} onChange={update} /></div> :
                def.kind === 'toggle' ? <div className="vst3-select" key={id}><Toggle label={def.label} on={value >= .5} onChange={(on) => update(Number(on))} /></div> :
                <Knob key={id} def={def} value={value} size={43} onChange={update} {...gesture(id)} />;
            })}
          </div></fieldset>)}
        </div>
      </section>
      <footer className="vst3-status"><div className="vst3-toggle"><Toggle label="Rack bypass" on={bypass} onChange={(on) => write(0, Number(on))} /></div>
        <span className="vk-label">Live: Configure → move a control</span><span className="vk-mono">{release ? `v${release}` : ''}</span></footer>
    </main>
  );
}

createRoot(document.getElementById('root')!).render(<Rack />);
