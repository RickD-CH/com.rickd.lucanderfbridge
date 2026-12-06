'use strict';

/**
 * Pure helpers that translate "set value X" into relative key presses.
 * The lamp has no feedback, so everything is computed from the remembered
 * state. Reaching an end stop (0 or 1) always plays the whole recorded
 * sequence (n = 0) so the lamp is really at the stop and the remembered
 * value is true again (re-sync).
 */

const END_EPSILON = 0.01;

function clamp01(v) {
  return Math.min(1, Math.max(0, v));
}

/**
 * @param {number} current remembered value 0..1
 * @param {number} target  wanted value 0..1
 * @param {{up:number, down:number}} full packets for the full range per direction
 * @returns {{cmd:'up'|'down', n:number}|null} null = nothing to send
 */
function planDim(current, target, full) {
  const t = clamp01(target);
  const c = clamp01(current);
  if (t >= 1 - END_EPSILON) return { cmd: 'up', n: 0 };
  if (t <= END_EPSILON) return { cmd: 'down', n: 0 };
  const delta = t - c;
  if (delta > 0) {
    const n = Math.round(delta * full.up);
    return n > 0 ? { cmd: 'up', n } : null;
  }
  const n = Math.round(-delta * full.down);
  return n > 0 ? { cmd: 'down', n } : null;
}

/**
 * Homey light_temperature: 0 = cold, 1 = warm.
 * @param {{cooler:number, warmer:number}} full
 */
function planTemperature(current, target, full) {
  const t = clamp01(target);
  const c = clamp01(current);
  if (t >= 1 - END_EPSILON) return { cmd: 'warmer', n: 0 };
  if (t <= END_EPSILON) return { cmd: 'cooler', n: 0 };
  const delta = t - c;
  if (delta > 0) {
    const n = Math.round(delta * full.warmer);
    return n > 0 ? { cmd: 'warmer', n } : null;
  }
  const n = Math.round(-delta * full.cooler);
  return n > 0 ? { cmd: 'cooler', n } : null;
}

/**
 * New remembered value after relative key presses of `packets` packets.
 * sign: +1 = towards 1, -1 = towards 0.
 */
function applyPackets(current, sign, packets, fullPackets) {
  if (!packets) return sign > 0 ? 1 : 0;
  return clamp01(current + (sign * packets) / fullPackets);
}

module.exports = {
  planDim, planTemperature, applyPackets, clamp01,
};
