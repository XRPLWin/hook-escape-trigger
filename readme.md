# Escape trigger

> **⚠️ UNTESTED / WORK IN PROGRESS / EXPERIMENTAL** This is a sample, not a reviewed or audited hook. So far it
> has only been run on Xahau Testnet with throwaway accounts, and the Cron path has not been run at
> all. Do not install it on Mainnet or on an account that holds real funds.

A hook that protects an account whose keys may have been stolen. An organisation (such as
onexah.io) keeps one switch for many accounts. When it turns the switch on, every account running
this hook is locked, and its funds are moved to a destination the owner chose in advance.

## Why

This is protection for users, aimed at Evernode hosts. In a past Evernode hack, the attacker took
the hosts' seeds and emptied the accounts over a day or two. With this hook, one global switch moves
the funds to safety straight away.

## How it works

The hook is installed on the user's account and watches one hook state entry on the organisation's
account: the switch.

- **Switch off:** the hook does nothing, and every transaction goes through.
- **Switch on:** every transaction the account sends is rejected (payments, SetHook, SetRegularKey,
  and all other types). Someone holding the seed cannot move funds or remove the hook.
- **Sweep:** while the switch is on, any other run of the hook sends all spendable XAH, and the full
  balance of each listed token, to the destination. A run can be a Cron tick, or any incoming
  transaction, such as an Invoke the organisation sends to each account.

The switch only decides *when*. *Where* the funds go is the destination the owner set at install,
so whoever controls the switch cannot send anyone's funds elsewhere.

**Expiry:** the hook guards the account up to `UNTIL` and no further. After that, it does nothing:
no lock and no sweep, even with the switch on. A switch left on by mistake, or an organisation that
disappears, cannot lock an account forever. `UNTIL` can be at most one year ahead. If it is more
than a year past the current ledger, the hook treats it as a bad setting and does nothing, so a
mistyped far-future value never locks anything. Owners renew once a year by updating `UNTIL` (or
reinstalling), and the app should remind them before it runs out. Renewing needs the switch off,
because a SetHook is blocked while it is on.

The switch is on when its state entry exists and holds a non-zero value (`01`, or a uint64 `1` in
either byte order). If the entry is missing, empty or zero, the switch is off.

## Parameters

| Name    | Bytes | Value                                              |          |
|---------|-------|----------------------------------------------------|----------|
| `DEST`  | 20    | destination account id                             | required |
| `TAG`   | 4     | destination tag, big-endian                        | optional |
| `UNTIL` | 4     | guard up to this ledger close time: seconds since the Ripple epoch (2000-01-01), big-endian, at most one year ahead | required |
| `ORG`   | 20    | account that holds the switch                      | required |
| `NS`    | 32    | the switch's namespace (missing means the zero namespace) | optional |
| `KEY`   | 32    | the switch's state key                             | required |
| `T1`–`T4` | 40  | a token to sweep: currency (20) + issuer (20)      | optional |

If a required parameter is missing, the hook does nothing and lets everything through.

## Install

- **HookOn:** every transaction type, SetHook included:
  `0000000000000000000000000000000000000000000000000000000000400000`
- **HookCanEmit:** Payment only.
- **For Cron:** a Cron runs the hook as a weak party. It also needs the hook flag hsfCOLLECT (4),
  AccountSet SetFlag 11 (asfTshCollect) on the account, and a CronSet.

The destination must already exist. If it requires a destination tag, set `TAG`.

## On an Evernode host

While the switch is off, the host account works as before. The hook only reads the switch and lets
the transaction through, so heartbeats, lease offers, EVR payments, registration updates, trust
lines and SetHook are not affected. Three side effects:

- **Slightly higher fees.** The hook runs on every transaction, so each one costs a little more:
  the host's own, and incoming ones where the host is the destination (the sender pays those).
  `evernode-js-client` (checked in 0.6.61) prices transactions with the `fee` command on the signed
  blob, which includes hook costs. Custom tooling that sets a fixed fee could fail with an
  insufficient-fee error.
- **Switch on means the host stops working.** Every outgoing transaction is rejected, so heartbeats
  stop and the host goes inactive. This is intended: the account is being evacuated.
- **It can run alongside hostguard,** a separate hook sample for Evernode hosts. hostguard only limits
  transactions signed with the master key. The sweep payments are emitted by the hook and carry no
  signing key, so hostguard lets them through. This is from reading the code; the two have not been
  tested together.

Not yet tested on a real Evernode host. The next step is a Testnet host running the Evernode
software with the hook installed, checking that heartbeats and lease operations still succeed.

To cut the extra fee on incoming transactions, the current xahaud source can set the incoming and
outgoing triggers separately (HookOnIncoming / HookOnOutgoing): run on every outgoing type, but only
on Invoke and Cron for incoming ones. Check that the amendment is enabled on Mainnet before relying
on it.

## Build and test

You need docker and node (20 or later).

```sh
npm install
./build.sh               # build/escape.wasm and build/switch.wasm, checked by guard-checker
node test-testnet.mjs    # live test on Xahau Testnet
```

The first `./build.sh` builds the toolchain images from the `Dockerfile` (clang and hook-cleaner,
guard-checker), pinned to fixed versions. It prints each hook's HookHash: compare it with the
HookHash of a hook installed on ledger to confirm the code there is this code.

## Files

- `escape.c`: the hook, installed on each protected account.
- `switch.c`: the organisation's side. Only a hook can write hook state, so the organisation turns
  the switch on or off by sending itself an Invoke with the parameters `KEY` (32 bytes) and `VAL`
  (`01` for on, `00` for off). Install it with HookOn set to Invoke only. Its namespace is the `NS`
  that `escape.c` is given.
- `build.sh`: builds both hooks and runs guard-checker on them.
- `Dockerfile`: the toolchain images `build.sh` uses.
- `include/`: the hook API headers, copied unchanged from
  [xahaud](https://github.com/Xahau/xahaud) (ISC license, see `include/README.md`).
- `test-testnet.mjs`: a live test on Xahau Testnet: lock, sweep and expiry. It takes accounts from the faucet (about one a minute), or creates them from a funded Testnet
  account with `FUNDER=<seed>`.

## Limits

- Before the switch is on, a thief with the seed can remove the hook just as the owner can; the two
  cannot be told apart. The hook protects accounts the thief has not emptied yet, so watch for
  hooks disappearing.
- While the switch is on, the owner is locked out too, until the organisation turns it off or `UNTIL`
  passes.
- If a second sweep lands while an earlier one is still pending, it fails with a tec code and costs
  one fee. Nothing is lost.
- The Cron path has not been tested yet. The Testnet test triggers the sweep with Invokes.

## License

MIT, see `LICENSE`. The headers in `include/` are xahaud's, under the ISC license.
