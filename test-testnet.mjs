// Live test of escape.c + switch.c on Xahau Testnet with faucet accounts.
// Run ./build.sh first. Reuse accounts: SEEDS=user,dest,org,gw node test-testnet.mjs
// Skip the faucet: FUNDER=<seed of a funded Testnet account> node test-testnet.mjs
// Needs the xahau npm packages of the xahaucards project (XAHAUCARDS=/path to override).
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
const HERE = dirname(fileURLToPath(import.meta.url));
const XC = process.env.XAHAUCARDS ?? resolve(HERE, '../../../../xahaucards.com');
const require = createRequire(XC + '/package.json');
const { Client, Wallet, encode } = require('xahau');
const { decodeAccountID } = require('xahau-address-codec');

const WS = 'wss://xahau-test.net', NID = 21338;
const DIR = HERE + '/build/';
const hex = (b) => Buffer.from(b).toString('hex').toUpperCase();
const nm = (s) => hex(Buffer.from(s));
const acct = (a) => hex(decodeAccountID(a));
const ALL = (1n << 256n) - 1n;
const h256 = (v) => v.toString(16).toUpperCase().padStart(64, '0');
const HOOK_ON_ALL = h256(1n << 22n);
const HOOK_ON_INVOKE = h256(ALL & ~(1n << 99n) & ~(1n << 22n));
const CAN_EMIT_PAYMENT = h256(ALL & ~1n);
const NS = createHash('sha256').update('escape-switch').digest('hex').toUpperCase();
const KEY = createHash('sha256').update('global').digest('hex').toUpperCase();
const ZERO = '0'.repeat(64);
const EVR = hex(Buffer.concat([Buffer.alloc(12), Buffer.from('EVR'), Buffer.alloc(5)]));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function faucet(label) {
  for (let i = 1; i <= 10; i++) {
    const r = await fetch('https://xahau-test.net/accounts', { method: 'POST' });
    const b = r.ok ? await r.json().catch(() => ({})) : {};
    if (b.account?.classicAddress) { console.log(`  ${label} ${b.account.classicAddress}`); return b.account.secret; }
    console.log(`  ${label}: faucet busy, retry in 30s`); await sleep(30000);
  }
  throw new Error('faucet');
}

const walletOf = (s) => Wallet.fromSeed(s, { algorithm: s.startsWith('sEd') ? 'ed25519' : 'secp256k1' });
const c = new Client(WS);
await c.connect();

// Accounts: SEEDS reuses them; FUNDER (a funded seed) creates them with 100 XAH each, which skips
// the faucet's one-a-minute limit; otherwise the faucet.
const given = process.env.SEEDS?.split(',');
const funder = process.env.FUNDER ? walletOf(process.env.FUNDER) : null;
const labels = ['user', 'dest', 'org', 'gw'];
const seeds = [];
for (let i = 0; i < 4; i++) {
  if (given?.[i]) { seeds.push(given[i]); continue; }
  if (!funder) { seeds.push(await faucet(labels[i])); continue; }
  const w = Wallet.generate();
  const r = await submit(funder, { TransactionType: 'Payment', Destination: w.classicAddress, Amount: '100000000' });
  if (r.code !== 'tesSUCCESS') throw new Error(`funding ${labels[i]}: ${r.code}`);
  console.log(`  ${labels[i]} ${w.classicAddress}  (funded by ${funder.classicAddress})`);
  seeds.push(w.seed);
}
console.log(`  SEEDS=${seeds.join(',')}`);
const [U, D, O, G] = seeds.map(walletOf);

for (const w of [U, D, O, G]) {
  for (let i = 0; ; i++) {
    const ok = await c.request({ command: 'account_info', account: w.classicAddress, ledger_index: 'validated' }).then(() => true).catch(() => false);
    if (ok) break; if (i > 30) throw new Error('not funded ' + w.classicAddress); await sleep(2000);
  }
}

async function submit(w, tx) {
  const p = await c.autofill({ ...tx, Account: w.classicAddress, NetworkID: NID });
  const { result: l } = await c.request({ command: 'ledger', ledger_index: 'validated' });
  p.LastLedgerSequence = l.ledger_index + 20;
  const { result } = await c.request({ command: 'fee', tx_blob: encode({ ...p, Fee: '10', SigningPubKey: '' }) });
  p.Fee = result.drops.base_fee;
  const r = await c.submitAndWait(w.sign(p).tx_blob);
  const m = r.result.meta;
  const ex = (m.HookExecutions ?? []).map((e) => {
    const x = e.HookExecution;
    return `${x.HookAccount === U.classicAddress ? 'user' : x.HookAccount === O.classicAddress ? 'org' : x.HookAccount} rc=${parseInt(x.HookReturnCode, 16)} emits=${x.HookEmitCount} "${Buffer.from(x.HookReturnString, 'hex').toString()}"`;
  });
  return { code: m.TransactionResult, ex, hash: r.result.hash };
}

let failures = 0;
async function step(label, w, tx, want) {
  const r = await submit(w, tx);
  const ok = want === undefined || r.code === want;
  if (!ok) failures++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${label}: ${r.code}${want && !ok ? ` (wanted ${want})` : ''}`);
  for (const e of r.ex) console.log(`       ${e}`);
  return r;
}

async function balances(tag) {
  const info = async (a) => (await c.request({ command: 'account_info', account: a, ledger_index: 'validated' })).result.account_data;
  const line = async (a) => ((await c.request({ command: 'account_lines', account: a, peer: G.classicAddress, ledger_index: 'validated' })).result.lines[0]?.balance ?? '-');
  const u = await info(U.classicAddress), d = await info(D.classicAddress);
  console.log(`       [${tag}] user ${u.Balance} drops, owners ${u.OwnerCount}, EVR ${await line(U.classicAddress)} | dest ${d.Balance} drops, EVR ${await line(D.classicAddress)}`);
  return { u, d };
}

// UNTIL: a ledger close time (seconds since the Ripple epoch), 4 bytes big-endian.
const closeTime = async () => (await c.request({ command: 'ledger', ledger_index: 'validated' })).result.ledger.close_time;
const until = (t) => t.toString(16).toUpperCase().padStart(8, '0');
const setUntil = (t) => ({ TransactionType: 'SetHook', Hooks: [{ Hook: { HookParameters: params({ UNTIL: until(t) }) } }] });
const probe = { TransactionType: 'AccountSet' };

const pay = (to, amount, extra = {}) => ({ TransactionType: 'Payment', Destination: to, Amount: amount, ...extra });
const evr = (v) => ({ currency: 'EVR', issuer: G.classicAddress, value: v });
const params = (o) => Object.entries(o).map(([k, v]) => ({ HookParameter: { HookParameterName: nm(k), HookParameterValue: v } }));

console.log('\nsetup');
await step('gateway DefaultRipple', G, { TransactionType: 'AccountSet', SetFlag: 8 }, 'tesSUCCESS');
await step('user trusts EVR', U, { TransactionType: 'TrustSet', LimitAmount: evr('1000000') }, 'tesSUCCESS');
await step('dest trusts EVR', D, { TransactionType: 'TrustSet', LimitAmount: evr('1000000') }, 'tesSUCCESS');
await step('gateway sends user 1234.5 EVR', G, pay(U.classicAddress, evr('1234.5')), 'tesSUCCESS');
await step('org installs switch', O, { TransactionType: 'SetHook', Hooks: [{ Hook: {
  CreateCode: hex(readFileSync(DIR + 'switch.wasm')), HookOn: HOOK_ON_INVOKE, HookNamespace: NS, HookApiVersion: 0, Flags: 1 } }] }, 'tesSUCCESS');
await step('user installs escape', U, { TransactionType: 'SetHook', Hooks: [{ Hook: {
  CreateCode: hex(readFileSync(DIR + 'escape.wasm')), HookOn: HOOK_ON_ALL, HookCanEmit: CAN_EMIT_PAYMENT, HookNamespace: ZERO, HookApiVersion: 0, Flags: 1,
  HookParameters: params({ DEST: acct(D.classicAddress), ORG: acct(O.classicAddress), NS, KEY, T1: EVR + acct(G.classicAddress), UNTIL: until(await closeTime() + 3600) }) } }] }, 'tesSUCCESS');
await balances('start');

console.log('\nswitch off');
await step('user pays 1 XAH (passes)', U, pay(D.classicAddress, '1000000'), 'tesSUCCESS');
await step('org pings user (no sweep)', O, { TransactionType: 'Invoke', Destination: U.classicAddress }, 'tesSUCCESS');

console.log('\nswitch on');
await step('org turns switch on', O, { TransactionType: 'Invoke', HookParameters: params({ KEY, VAL: '01' }) }, 'tesSUCCESS');
await step('user pays 1 XAH (locked)', U, pay(D.classicAddress, '1000000'), 'tecHOOK_REJECTED');
await step('user sends EVR (locked)', U, pay(D.classicAddress, evr('1')), 'tecHOOK_REJECTED');
await step('user removes hook (locked)', U, { TransactionType: 'SetHook', Hooks: [{ Hook: { CreateCode: '', Flags: 1 } }] }, 'tecHOOK_REJECTED');
await step('user sets regular key (locked)', U, { TransactionType: 'SetRegularKey', RegularKey: G.classicAddress }, 'tecHOOK_REJECTED');
const before = await balances('before sweep');
await step('org pings user (sweep)', O, { TransactionType: 'Invoke', Destination: U.classicAddress }, 'tesSUCCESS');
await sleep(12000);
const after = await balances('after sweep');
const emitted = (await c.request({ command: 'account_tx', account: U.classicAddress, limit: 6 })).result.transactions
  .filter((t) => (t.tx ?? t.tx_json)?.EmitDetails);
for (const t of emitted) { const tx = t.tx ?? t.tx_json; console.log(`       emitted ${tx.TransactionType} ${JSON.stringify(tx.Amount)} fee ${tx.Fee} -> ${t.meta.TransactionResult}`); }
await step('org pings again (nothing left)', O, { TransactionType: 'Invoke', Destination: U.classicAddress }, 'tesSUCCESS');

console.log('\nexpiry');
await step('org turns switch off', O, { TransactionType: 'Invoke', HookParameters: params({ KEY, VAL: '00' }) }, 'tesSUCCESS');
// The sweep left the user at its reserve; updating a hook parameter needs a little more.
await step('dest tops user up 20 XAH', D, pay(U.classicAddress, '20000000'), 'tesSUCCESS');
await step('user sets UNTIL two years ahead', U, setUntil(await closeTime() + 2 * 365 * 86400), 'tesSUCCESS');
await step('org turns switch on', O, { TransactionType: 'Invoke', HookParameters: params({ KEY, VAL: '01' }) }, 'tesSUCCESS');
await step('user AccountSet (too far ahead: not locked)', U, probe, 'tesSUCCESS');
const end = await closeTime() + 60;
await step('user sets UNTIL a minute ahead', U, setUntil(end), 'tesSUCCESS');
await step('user AccountSet (locked)', U, probe, 'tecHOOK_REJECTED');
while (await closeTime() <= end) await sleep(4000);
await step('user AccountSet (expired: not locked)', U, probe, 'tesSUCCESS');
await step('user removes hook (expired)', U, { TransactionType: 'SetHook', Hooks: [{ Hook: { CreateCode: '', Flags: 1 } }] }, 'tesSUCCESS');
await step('org turns switch off', O, { TransactionType: 'Invoke', HookParameters: params({ KEY, VAL: '00' }) }, 'tesSUCCESS');
await balances('end');

console.log(failures ? `\n${failures} step(s) failed` : '\nall steps as expected');
await c.disconnect();
process.exit(failures ? 1 : 0);
