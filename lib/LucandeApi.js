'use strict';

const http = require('http');

/**
 * Minimal client for the Lucande RF bridge (ESP32 HTTP API).
 * The bridge handles one command at a time and only answers once the radio
 * burst is finished, so timeouts scale with the number of packets.
 */
class LucandeApi {

  constructor({ host }) {
    this.host = host;
  }

  _request(path, timeoutMs) {
    return new Promise((resolve, reject) => {
      const req = http.request({
        host: this.host,
        port: 80,
        path,
        method: 'GET',
        timeout: timeoutMs,
        agent: false,
      }, (res) => {
        let body = '';
        res.setEncoding('utf8');
        res.on('data', (c) => { body += c; });
        res.on('end', () => {
          let json = null;
          try { json = JSON.parse(body); } catch (e) { /* not json */ }
          if (res.statusCode >= 200 && res.statusCode < 300) return resolve(json || body);
          const err = new Error(`Bridge answered HTTP ${res.statusCode}`);
          err.statusCode = res.statusCode;
          return reject(err);
        });
      });
      req.on('timeout', () => req.destroy(new Error('Bridge timeout')));
      req.on('error', reject);
      req.end();
    });
  }

  /**
   * Events of the original remote. Without `since` only the current counter
   * is returned (no events), so a fresh start does not replay history.
   */
  getEvents(since) {
    const q = Number.isFinite(since) ? `?since=${since}` : '';
    return this._request(`/events${q}`, 5000);
  }

  getStatus() {
    return this._request('/status', 8000);
  }

  /**
   * @param {string} cmd  power|night|cct|cct1..3|off60|up|down|cooler|warmer
   * @param {number} [n]  packets for held keys (0/undefined = whole sequence)
   */
  sendCommand(cmd, n) {
    const packets = Number.isFinite(n) && n > 0 ? Math.round(n) : 0;
    const query = packets > 0 ? `?n=${packets}` : '';
    const estimate = packets > 0 ? packets : 20;
    const timeout = 2000 + estimate * 300;
    return this._request(`/cmd/${encodeURIComponent(cmd)}${query}`, timeout);
  }

}

module.exports = LucandeApi;
