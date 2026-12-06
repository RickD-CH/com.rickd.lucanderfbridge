'use strict';

const GAP_MS = 600;     // longer pause between packets = a new key press
const CLOSE_MS = 700;   // silence after the last packet closes a press
const DEDUPE_MS = 400;  // same radio packet repeated / bit-error copies within this time

function parseRaw(raw) {
  if (typeof raw !== 'string' || raw.length !== 18) return null;
  const d = [];
  for (let i = 0; i < 18; i += 2) {
    const v = parseInt(raw.slice(i, i + 2), 16);
    if (Number.isNaN(v)) return null;
    d.push(v);
  }
  return d;
}

/**
 * Key from the 9 payload bytes after the remote id.
 * d[2] is the key type. For key pairs the two lowest bits of d[1] tell them apart:
 * 01 = first of the pair (up, cooler, night), 10 = second (down, warmer, cct).
 * (The upper bits of that nibble vary, so the whole nibble must not be compared.)
 * Returns null for noise / unknown packets.
 */
function classify(d) {
  if (!d || d.length !== 9 || d[8] !== 0x00) return null;
  const pair = d[1] & 0x03;
  switch (d[2]) {
    case 0x18: return 'power';
    case 0x98: return pair === 1 ? 'up' : pair === 2 ? 'down' : null;
    case 0x58: return pair === 1 ? 'cooler' : pair === 2 ? 'warmer' : null;
    case 0xD8: return pair === 1 ? 'night' : pair === 2 ? 'cct' : null;
    case 0xD9:
    case 0xDA: return 'cct';
    case 0x59: return 'off60';
    default: return null;
  }
}

/** Counter identity of a packet: same value = same radio packet, even with bit errors elsewhere. */
function identity(d) {
  return `${d[0] & 3}-${d[4] & 3}-${d[1] >> 4}-${d[2]}`;
}

/**
 * Re-classifies raw bridge events, drops noise and duplicates.
 * @param {{id:number,ms:number,raw:string}[]} events
 * @param {{id:string,ms:number}|null} last state carried over between polls
 * @returns {{events:{key:string,ms:number}[], last:object|null}}
 */
function normalizeEvents(events, last) {
  const out = [];
  let prev = last;
  for (const ev of events) {
    const d = parseRaw(ev.raw);
    const key = classify(d ? d.slice(0, 9) : null);
    if (!key) continue;
    const id = identity(d);
    if (prev && prev.id === id && ev.ms - prev.ms <= DEDUPE_MS) {
      prev = { id, ms: ev.ms };
      continue;
    }
    prev = { id, ms: ev.ms };
    out.push({ key, ms: ev.ms });
  }
  return { events: out, last: prev };
}

/**
 * Groups remote events (one per distinct radio packet) into key presses.
 * A held key sends a new packet every ~210 ms, so `count` is roughly the
 * hold time in packet units, the same unit the bridge uses for `up/down n=`.
 *
 * @param {{key:string,count:number,lastMs:number}|null} open press still open from the last poll
 * @param {{key:string,ms:number}[]} events new events in order
 * @param {number} nowMs bridge uptime in ms (same clock as event.ms)
 * @returns {{closed: {key:string,count:number}[], open: object|null}}
 */
function groupEvents(open, events, nowMs) {
  const closed = [];
  let group = open;
  for (const ev of events) {
    if (group && ev.key === group.key && ev.ms - group.lastMs <= GAP_MS) {
      group.count += 1;
      group.lastMs = ev.ms;
    } else {
      if (group) closed.push({ key: group.key, count: group.count });
      group = { key: ev.key, count: 1, lastMs: ev.ms };
    }
  }
  if (group && nowMs - group.lastMs > CLOSE_MS) {
    closed.push({ key: group.key, count: group.count });
    group = null;
  }
  return { closed, open: group };
}

module.exports = {
  groupEvents, normalizeEvents, classify, parseRaw, GAP_MS, CLOSE_MS,
};
