'use strict';

const assert = require('assert');
const { planDim, planTemperature, applyPackets } = require('../lib/plan');

const full = { up: 20, down: 13, cooler: 18, warmer: 19 };

assert.deepStrictEqual(planDim(0.5, 1, full), { cmd: 'up', n: 0 });
assert.deepStrictEqual(planDim(0.5, 0, full), { cmd: 'down', n: 0 });
assert.deepStrictEqual(planDim(0.5, 0.75, full), { cmd: 'up', n: 5 });
assert.deepStrictEqual(planDim(0.5, 0.25, full), { cmd: 'down', n: 3 });
assert.strictEqual(planDim(0.5, 0.51, full), null);
assert.deepStrictEqual(planTemperature(0.5, 1, full), { cmd: 'warmer', n: 0 });
assert.deepStrictEqual(planTemperature(0.5, 0.2, full), { cmd: 'cooler', n: 5 });
assert.strictEqual(applyPackets(0.5, 1, 0, 20), 1);
assert.strictEqual(applyPackets(0.5, -1, 0, 13), 0);
assert.strictEqual(applyPackets(0.5, 1, 5, 20), 0.75);
console.log('ok');
