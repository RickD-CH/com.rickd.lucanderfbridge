'use strict';

const assert = require('assert');
const { groupEvents, normalizeEvents, classify, parseRaw } = require('../lib/remote');

// A held "up" key: 4 packets 210 ms apart, then silence.
let r = groupEvents(null, [
  { key: 'up', ms: 1000 }, { key: 'up', ms: 1210 }, { key: 'up', ms: 1420 }, { key: 'up', ms: 1630 },
], 1700);
assert.deepStrictEqual(r.closed, []);           // still open (only 70 ms silence)
assert.strictEqual(r.open.count, 4);

// Next poll, 2 s later, no new events: the press is closed.
r = groupEvents(r.open, [], 3700);
assert.deepStrictEqual(r.closed, [{ key: 'up', count: 4 }]);
assert.strictEqual(r.open, null);

// A press split across two polls stays one press.
let a = groupEvents(null, [{ key: 'down', ms: 100 }, { key: 'down', ms: 310 }], 400);
let b = groupEvents(a.open, [{ key: 'down', ms: 520 }], 600);
assert.deepStrictEqual(b.closed, []);
assert.strictEqual(b.open.count, 3);

// Different keys / long gaps are separate presses.
r = groupEvents(null, [{ key: 'power', ms: 0 }, { key: 'power', ms: 5000 }, { key: 'up', ms: 5100 }], 9000);
assert.deepStrictEqual(r.closed, [
  { key: 'power', count: 1 }, { key: 'power', count: 1 }, { key: 'up', count: 1 },
]);
// Real capture (held "Heller", then On/Off): noise and bit-error copies are removed.
const cap = [
  [101408, '2DE9980100B9CE2000'], [101422, '2DE9980100F9CE2000'], [101431, '2DE9980100B9CE2000'],
  [101610, '2FE9980102BB034000'], [101834, '2C19980101BAB78400'], [102043, '2E19980103B87AE400'],
  [102055, '3E19980103B87AE400'], [102059, '2E19980103B87AE400'], [102065, '2E19801803FF455575'],
  [102073, '2E19980103B87AE400'], [102269, '2D199801007B087800'], [102476, '2F1998010279C51800'],
  [102499, '2F19B8000279C51800'], [102502, '2F1998010279C51800'], [102692, '2C999801017A4C1800'],
  [102916, '2E9998010378817800'], [102964, '2E999801037881F800'], [102970, '2E9998010378817800'],
  [105014, '2D9A180103BA857C00'], [107128, '2F9A18010079B24000'],
].map(([ms, raw], id) => ({ id, ms, raw }));
const norm = normalizeEvents(cap, null);
assert.deepStrictEqual(norm.events.map((e) => e.key), ['up', 'up', 'up', 'up', 'up', 'up', 'up', 'up', 'power', 'power']);
const g = groupEvents(null, norm.events, 114588);
assert.deepStrictEqual(g.closed, [{ key: 'up', count: 8 }, { key: 'power', count: 1 }, { key: 'power', count: 1 }]);

// Older recordings classify the same way (low nibble differs, key does not).
assert.strictEqual(classify(parseRaw('2E2D98010 39EBBA800'.replace(' ', ''))), 'up');
assert.strictEqual(classify(parseRaw('2F0E98010 06C826000'.replace(' ', ''))), 'down');
assert.strictEqual(classify(parseRaw('2DF958010 0664 34C00'.replace(/ /g, ''))), 'cooler');
assert.strictEqual(classify(parseRaw('2C265801 0254 24840 0'.replace(/ /g, ''))), 'warmer');
assert.strictEqual(classify(parseRaw('2E C61801 01E408DC00'.replace(/ /g, ''))), 'power');
assert.strictEqual(classify(parseRaw('2F9DD8030280 100400'.replace(/ /g, ''))), 'night');
assert.strictEqual(classify(parseRaw('2CBED80302 208D6800'.replace(/ /g, ''))), 'cct');
console.log('remote ok');
