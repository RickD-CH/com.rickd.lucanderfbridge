'use strict';

const Homey = require('homey');
const LucandeApi = require('../../lib/LucandeApi');

const DEFAULT_HOST = '192.168.0.120';

class LucandeDriver extends Homey.Driver {

  async onInit() {
    this.log('Lucande driver initialized');
  }

  _discovered() {
    try {
      const strategy = this.getDiscoveryStrategy();
      return Object.values(strategy.getDiscoveryResults());
    } catch (err) {
      return [];
    }
  }

  async onPair(session) {
    let host = null;
    let bridgeId = null;
    let status = null;

    session.setHandler('get_default_host', async () => {
      const found = this._discovered()[0];
      return found ? found.address : DEFAULT_HOST;
    });

    session.setHandler('check_host', async (value) => {
      const candidate = String(value || '').trim();
      if (!candidate) throw new Error(this.homey.__('pair.no_host'));
      try {
        status = await new LucandeApi({ host: candidate }).getStatus();
      } catch (err) {
        throw new Error(this.homey.__('pair.unreachable', { host: candidate }));
      }
      host = candidate;
      const match = this._discovered().find((r) => r.address === candidate);
      bridgeId = match ? match.id : null;
      return true;
    });

    session.setHandler('list_devices', async () => {
      if (!host) throw new Error(this.homey.__('pair.no_host'));
      const id = bridgeId || `lucande-${(status && status.ip) || host}`;
      return [{
        name: 'Lucande LC001-08',
        data: { id },
        settings: { host, bridge_id: bridgeId || '' },
      }];
    });
  }

}

module.exports = LucandeDriver;
