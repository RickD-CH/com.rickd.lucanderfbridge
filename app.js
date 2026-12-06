'use strict';

const Homey = require('homey');

class LucandeApp extends Homey.App {

  async onInit() {
    const action = (id, fn) => this.homey.flow.getActionCard(id)
      .registerRunListener(async (args) => fn(args.device, args));

    action('night_light', (d) => d.nightLight());
    action('cycle_temperature', (d) => d.cycleTemperature());
    action('switch_off_in_60', (d) => d.switchOffIn60());
    action('press_power', (d) => d.pressPower());
    action('dim_step_up', (d, a) => d.stepDim(Number(a.percent)));
    action('dim_step_down', (d, a) => d.stepDim(-Number(a.percent)));
    action('temperature_step_warmer', (d, a) => d.stepTemperature(Number(a.percent)));
    action('temperature_step_cooler', (d, a) => d.stepTemperature(-Number(a.percent)));
    action('correct_state', (d, a) => d.correctState(a.state === 'on'));

    action('set_scene', (d, a) => d.setScene({ dimPercent: Number(a.dim), temperaturePercent: Number(a.temperature) }));
    action('fade_to', (d, a) => d.fadeTo({ targetPercent: Number(a.target), minutes: Number(a.minutes) }));
    action('switch_off_after', (d, a) => d.switchOffAfter(Number(a.minutes)));
    action('sleep_timer', (d, a) => d.fadeTo({ targetPercent: 0, minutes: Number(a.minutes), switchOff: true }));
    action('resync', (d) => d.resync());
    action('dim_toggle_extremes', (d) => d.toggleDimExtremes());
    action('set_remembered_state', (d, a) => d.setRememberedState({
      on: a.state,
      dimPercent: Number(a.dim),
      temperaturePercent: Number(a.temperature),
    }));

    this.homey.flow.getConditionCard('is_on')
      .registerRunListener(async (args) => args.device.isOn());
    this.homey.flow.getDeviceTriggerCard('remote_key')
      .registerRunListener(async (args, state) => args.key === 'any' || args.key === state.key);

    this.log('Lucande app initialized');
  }

}

module.exports = LucandeApp;
