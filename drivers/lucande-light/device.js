'use strict';

const Homey = require('homey');
const LucandeApi = require('../../lib/LucandeApi');
const {
  planDim, planTemperature, applyPackets, clamp01,
} = require('../../lib/plan');
const { groupEvents, normalizeEvents } = require('../../lib/remote');

const STATUS_POLL_MS = 60 * 1000;
const EVENT_POLL_MS = 2000;
const OFF60_MS = 60 * 1000;
const MIN_FADE_STEP_MS = 1500;
const CCT_GAP_MS = 600;
// The "white tone" key cycles WW -> NW -> CW -> WW. Homey light_temperature: 1 = warm, 0 = cool.
const PRESET_VALUE = [1, 0.5, 0];

class LucandeDevice extends Homey.Device {

  async onInit() {
    this._queue = Promise.resolve();
    this._busy = 0;
    this._off60Timer = null;
    this._available = true;
    this._failures = 0;
    this._fadeToken = 0;
    this._evSince = null;
    this._evGroup = null;
    this._evLast = null;
    this._evPolling = false;

    for (const cap of ['onoff', 'dim', 'light_temperature', 'flip_state', 'resync']) {
      if (!this.hasCapability(cap)) await this.addCapability(cap);
    }

    this._makeApi();
    await this._applyEnergy();

    this.registerMultipleCapabilityListener(
      ['onoff', 'dim', 'light_temperature'],
      (values) => this._onCapabilities(values),
      400,
    );
    this.registerCapabilityListener('flip_state', async () => {
      await this.correctState(!this.getCapabilityValue('onoff'));
    });
    this.registerCapabilityListener('resync', async () => this.resync());

    this._poll = this.homey.setInterval(() => this._checkReachable().catch(this.error), STATUS_POLL_MS);
    this._evPoll = this.homey.setInterval(() => this._pollEvents().catch(() => {}), EVENT_POLL_MS);
    this._checkReachable().catch(this.error);
  }

  onDeleted() {
    this._fadeToken++;
    if (this._poll) this.homey.clearInterval(this._poll);
    if (this._evPoll) this.homey.clearInterval(this._evPoll);
    this._clearOff60();
  }

  async onSettings({ newSettings, changedKeys }) {
    if (changedKeys.includes('host')) {
      this._makeApi(newSettings.host);
      this._evSince = null;
      this._checkReachable().catch(this.error);
    }
    if (changedKeys.includes('power_watts')) {
      await this._applyEnergy(Number(newSettings.power_watts));
    }
  }

  // ---- discovery (mDNS) ----------------------------------------------------

  onDiscoveryResult(result) {
    const known = this.getSetting('bridge_id');
    if (known && result.id === known) return true;
    if (result.id === this.getData().id) return true;
    // Older devices have no bridge id yet: recognise them by their address.
    return result.address === this.getSetting('host');
  }

  async onDiscoveryAvailable(result) {
    await this._adoptDiscovery(result);
  }

  async onDiscoveryAddressChanged(result) {
    await this._adoptDiscovery(result);
  }

  async _adoptDiscovery(result) {
    const settings = {};
    if (result.address && result.address !== this.getSetting('host')) settings.host = result.address;
    if (result.id && result.id !== this.getSetting('bridge_id')) settings.bridge_id = result.id;
    if (Object.keys(settings).length) {
      this.log('Discovery update:', JSON.stringify(settings));
      await this.setSettings(settings).catch(this.error);
      if (settings.host) {
        this._makeApi(settings.host);
        this._evSince = null;
        this._checkReachable().catch(this.error);
      }
    }
  }

  // ---- helpers -----------------------------------------------------------

  _makeApi(host) {
    this.api = new LucandeApi({ host: host || this.getSetting('host') });
  }

  async _applyEnergy(watts) {
    const w = Number.isFinite(watts) ? watts : Number(this.getSetting('power_watts'));
    if (!Number.isFinite(w) || w <= 0) return;
    try {
      await this.setEnergy({ approximation: { usageOn: w, usageOff: 0 } });
    } catch (err) {
      this.error('setEnergy failed:', err && err.message);
    }
  }

  _full() {
    return {
      up: Number(this.getSetting('dim_packets_up')) || 20,
      down: Number(this.getSetting('dim_packets_down')) || 13,
      cooler: Number(this.getSetting('cct_packets_cooler')) || 18,
      warmer: Number(this.getSetting('cct_packets_warmer')) || 19,
    };
  }

  _val(cap, fallback) {
    const v = this.getCapabilityValue(cap);
    return typeof v === 'number' ? v : fallback;
  }

  /** Serialise all radio commands: the bridge handles only one at a time. */
  _enqueue(task) {
    this._busy++;
    const run = this._queue.then(task, task);
    this._queue = run.catch(() => {}).then(() => { this._busy--; });
    return run;
  }

  _sleep(ms) {
    return new Promise((resolve) => { this.homey.setTimeout(resolve, ms); });
  }

  async _send(cmd, n) {
    try {
      let res;
      try {
        res = await this.api.sendCommand(cmd, n);
      } catch (first) {
        // Only repeat if the connection was never established; a timeout or reset
        // may mean the key press already went out (power is a toggle).
        const notConnected = ['ECONNREFUSED', 'EHOSTUNREACH', 'ENETUNREACH', 'EAI_AGAIN'];
        if (!first || !notConnected.includes(first.code)) throw first;
        this.log('Retrying after network error:', first && first.message);
        res = await this.api.sendCommand(cmd, n);
      }
      await this._markAvailable();
      return res;
    } catch (err) {
      await this._markUnavailable(err);
      throw new Error(this.homey.__('errors.bridge_unreachable'));
    }
  }

  async _markAvailable() {
    this._failures = 0;
    if (!this._available) {
      this._available = true;
      await this.setAvailable().catch(this.error);
    }
  }

  async _markUnavailable(err) {
    this.error('Bridge error:', err && err.message);
    this._failures += 1;
    // Weak WiFi on the bridge causes sporadic timeouts: only give up after 3 in a row.
    if (this._available && this._failures >= 3) {
      this._available = false;
      const detail = err && err.message ? ` (${err.message})` : '';
      await this.setUnavailable(`${this.homey.__('errors.bridge_unreachable')}${detail}`).catch(this.error);
    }
  }

  async _checkReachable() {
    try {
      await this.api.getStatus();
      await this._markAvailable();
    } catch (err) {
      await this._markUnavailable(err);
    }
  }

  _clearOff60() {
    if (this._offAfterTimer) {
      this.homey.clearTimeout(this._offAfterTimer);
      this._offAfterTimer = null;
    }
    if (this._off60Timer) {
      this.homey.clearTimeout(this._off60Timer);
      this._off60Timer = null;
    }
  }

  _cancelFade() {
    this._fadeToken++;
  }

  // ---- original remote (read by the Nano) ----------------------------------

  async _pollEvents() {
    if (this._evPolling || !this._available) return;
    if (this.getSetting('follow_remote') === false) return;
    this._evPolling = true;
    try {
      if (this._evSince === null) {
        const first = await this.api.getEvents();
        this._evSince = first.last;
        return;
      }
      const res = await this.api.getEvents(this._evSince);
      this._evSince = res.last;
      // While we transmit ourselves the Nano is deaf; a command in flight wins.
      const norm = normalizeEvents(res.events || [], this._evLast || null);
      this._evLast = norm.last;
      const { closed, open } = groupEvents(this._evGroup, norm.events, res.now_ms);
      this._evGroup = open;
      for (const group of closed) {
        await this._applyRemoteGroup(group);
      }
    } finally {
      this._evPolling = false;
    }
  }

  async _applyRemoteGroup(group) {
    const full = this._full();
    const { key, count } = group;
    this.log(`Remote: ${key} x${count}`);
    this._cancelFade();
    try {
      switch (key) {
        case 'power':
          this._clearOff60();
          await this.setCapabilityValue('onoff', !this.getCapabilityValue('onoff'));
          break;
        case 'night':
          this._clearOff60();
          await this.setCapabilityValue('onoff', true);
          break;
        case 'off60':
          this._clearOff60();
          this._off60Timer = this.homey.setTimeout(() => {
            this._off60Timer = null;
            this.setCapabilityValue('onoff', false).catch(this.error);
          }, OFF60_MS);
          break;
        case 'up':
          await this.setCapabilityValue('dim', applyPackets(this._val('dim', 1), 1, count, full.up));
          break;
        case 'down':
          await this.setCapabilityValue('dim', applyPackets(this._val('dim', 1), -1, count, full.down));
          break;
        case 'cct':
          await this._advancePreset();
          break;
        case 'warmer':
          await this.setStoreValue('cctPreset', null).catch(this.error);
          await this.setCapabilityValue('light_temperature', applyPackets(this._val('light_temperature', 0.5), 1, count, full.warmer));
          break;
        case 'cooler':
          await this.setStoreValue('cctPreset', null).catch(this.error);
          await this.setCapabilityValue('light_temperature', applyPackets(this._val('light_temperature', 0.5), -1, count, full.cooler));
          break;
        default:
          break;
      }
    } catch (err) {
      this.error('Applying remote key failed:', err && err.message);
    }
    this.homey.flow.getDeviceTriggerCard('remote_key')
      .trigger(this, { key, packets: count }, { key })
      .catch(this.error);
  }

  // ---- capability handling ----------------------------------------------

  _preset() {
    const v = this.getStoreValue('cctPreset');
    return Number.isInteger(v) && v >= 0 && v <= 2 ? v : null;
  }

  async _setPreset(i) {
    await this.setStoreValue('cctPreset', i).catch(this.error);
    if (i !== null) await this.setCapabilityValue('light_temperature', PRESET_VALUE[i]);
  }

  /** Remembered preset advanced by one key press (only if it is known). */
  async _advancePreset() {
    const cur = this._preset();
    if (cur !== null) await this._setPreset((cur + 1) % 3);
  }

  async _onCapabilities(values) {
    this._cancelFade();
    return this._enqueue(async () => {
      const wantOn = values.onoff;
      const wantDim = values.dim;
      const wantCct = values.light_temperature;
      const isOn = !!this.getCapabilityValue('onoff');

      // Power is a toggle: only press when the remembered state differs.
      // Setting dim or temperature implies "on".
      const mustBeOn = wantOn === true
        || (wantOn === undefined && (wantDim !== undefined || wantCct !== undefined));
      if (wantOn === false && isOn) {
        this._clearOff60();
        await this._send('power');
      } else if (mustBeOn && !isOn) {
        await this._send('power');
      }
      if (wantOn === false) return;

      const full = this._full();
      if (wantDim !== undefined) {
        const plan = planDim(this._val('dim', 1), wantDim, full);
        if (plan) {
          await this._send(plan.cmd, plan.n);
          const sign = plan.cmd === 'up' ? 1 : -1;
          const fullN = plan.cmd === 'up' ? full.up : full.down;
          await this.setCapabilityValue('dim', applyPackets(this._val('dim', 1), sign, plan.n, fullN));
        }
      }
      if (wantCct !== undefined) {
        // Three presets only: snap to the nearest. Unknown state -> go to cool (end stop) first.
        const target = wantCct >= 0.75 ? 0 : wantCct <= 0.25 ? 2 : 1;
        let cur = this._preset();
        if (cur === null) {
          await this._send('cooler', 0);
          cur = 2;
        }
        for (let i = (target - cur + 3) % 3; i > 0; i--) {
          await this._send('cct');
          await this._sleep(CCT_GAP_MS);
        }
        await this._setPreset(target);
      }
    });
  }

  // ---- flow actions ------------------------------------------------------

  isOn() {
    return !!this.getCapabilityValue('onoff');
  }

  /** Set remembered on/off state without sending anything. */
  async correctState(on) {
    this._clearOff60();
    await this.setCapabilityValue('onoff', !!on);
  }

  /** Set the remembered state completely (e.g. after the light lost mains power). */
  async setRememberedState({ on, dimPercent, temperaturePercent }) {
    this._clearOff60();
    this._cancelFade();
    if (on === 'on' || on === 'off') await this.setCapabilityValue('onoff', on === 'on');
    if (Number.isFinite(dimPercent)) await this.setCapabilityValue('dim', clamp01(dimPercent / 100));
    if (Number.isFinite(temperaturePercent)) {
      await this.setStoreValue('cctPreset', null).catch(this.error);
      await this.setCapabilityValue('light_temperature', clamp01(temperaturePercent / 100));
    }
  }

  /** Press the power key (toggle) and flip the remembered state. */
  async pressPower() {
    this._cancelFade();
    return this._enqueue(async () => {
      await this._send('power');
      this._clearOff60();
      await this.setCapabilityValue('onoff', !this.getCapabilityValue('onoff'));
    });
  }

  async nightLight() {
    this._cancelFade();
    return this._enqueue(async () => {
      await this._send('night');
      this._clearOff60();
      await this.setCapabilityValue('onoff', true);
    });
  }

  async cycleTemperature() {
    this._cancelFade();
    return this._enqueue(async () => {
      await this._send('cct');
      await this._advancePreset();
    });
  }

  /** Keep the current brightness and switch off after the given minutes. Any on/off command cancels it. */
  async switchOffAfter(minutes) {
    this._clearOff60();
    const ms = Math.max(1, Number(minutes) || 1) * 60 * 1000;
    this._offAfterTimer = this.homey.setTimeout(() => {
      this._offAfterTimer = null;
      if (!this.getCapabilityValue('onoff')) return;
      this.triggerCapabilityListener('onoff', false).catch(this.error);
    }, ms);
  }

  async switchOffIn60() {
    this._cancelFade();
    return this._enqueue(async () => {
      await this._send('off60');
      this._clearOff60();
      this._off60Timer = this.homey.setTimeout(() => {
        this._off60Timer = null;
        this.setCapabilityValue('onoff', false).catch(this.error);
      }, OFF60_MS);
    });
  }

  /** Relative change in percent of the full range (positive = brighter / warmer). */
  async stepDim(percent) {
    this._cancelFade();
    return this._enqueue(async () => {
      const current = this._val('dim', 1);
      const target = clamp01(current + percent / 100);
      const plan = planDim(current, target, this._full());
      if (!plan) return;
      await this._send(plan.cmd, plan.n);
      await this.setCapabilityValue('dim', target);
    });
  }

  /** Lowest level; if already there, highest. Full sequences resync the remembered state. */
  async toggleDimExtremes() {
    this._cancelFade();
    return this._enqueue(async () => {
      if (!this.getCapabilityValue('onoff')) {
        await this._send('power');
        await this.setCapabilityValue('onoff', true);
      }
      const atBottom = this._val('dim', 1) <= 0.1;
      const target = atBottom ? 1 : 0;
      await this._send(atBottom ? 'up' : 'down', 0);
      await this.setCapabilityValue('dim', target);
    });
  }

  async stepTemperature(percent) {
    this._cancelFade();
    return this._enqueue(async () => {
      await this.setStoreValue('cctPreset', null).catch(this.error);
      const current = this._val('light_temperature', 0.5);
      const target = clamp01(current + percent / 100);
      const plan = planTemperature(current, target, this._full());
      if (!plan) return;
      await this._send(plan.cmd, plan.n);
      await this.setCapabilityValue('light_temperature', target);
    });
  }

  /** Brightness and colour temperature in one go (percent, 0 = dark / cold, 100 = bright / warm). */
  async setScene({ dimPercent, temperaturePercent }) {
    const values = {};
    if (Number.isFinite(dimPercent)) values.dim = clamp01(dimPercent / 100);
    if (Number.isFinite(temperaturePercent)) values.light_temperature = clamp01(temperaturePercent / 100);
    values.onoff = true;
    await this._onCapabilities(values);
    if (values.dim !== undefined && this.getCapabilityValue('dim') !== values.dim) {
      await this.setCapabilityValue('dim', values.dim);
    }
  }

  /**
   * Known state: lights must be on. Drives to full brightness and warmest
   * white (both end stops), so the remembered values are true again.
   */
  async resync() {
    this._cancelFade();
    return this._enqueue(async () => {
      await this._send('up');
      await this.setCapabilityValue('dim', 1);
      await this._send('cooler', 0);   // end stop = cool white (CW)
      await this._send('cct');         // next preset = warm white (WW)
      await this._setPreset(0);
    });
  }

  /**
   * Smooth change over time. Each step is one key packet towards the target,
   * spread evenly over `minutes`. Any other command cancels the fade.
   */
  async fadeTo({ targetPercent, minutes, switchOff }) {
    const token = ++this._fadeToken;
    const full = this._full();
    const target = clamp01(targetPercent / 100);
    const duration = Math.max(0.1, Number(minutes) || 1) * 60 * 1000;

    if (!this.isOn() && !switchOff) {
      await this._enqueue(async () => {
        await this._send('power');
        await this.setCapabilityValue('onoff', true);
      });
    }

    const start = this._val('dim', 1);
    const dir = target >= start ? 1 : -1;
    const perFull = dir > 0 ? full.up : full.down;
    const steps = Math.max(1, Math.round(Math.abs(target - start) * perFull));
    const interval = Math.max(MIN_FADE_STEP_MS, duration / steps);

    for (let i = 0; i < steps; i++) {
      if (token !== this._fadeToken) return;
      await this._enqueue(async () => {
        await this._send(dir > 0 ? 'up' : 'down', 1);
        await this.setCapabilityValue('dim', applyPackets(this._val('dim', 1), dir, 1, perFull));
      });
      await this._sleep(interval);
    }
    if (token !== this._fadeToken) return;
    if (switchOff && this.isOn()) {
      await this._enqueue(async () => {
        await this._send('power');
        await this.setCapabilityValue('onoff', false);
      });
    }
  }

}

module.exports = LucandeDevice;
