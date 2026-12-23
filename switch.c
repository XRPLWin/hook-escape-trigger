/**
 * switch.c - the organisation's side of escape.c: the account that holds the
 * switch runs this, and flips the switch by sending itself an Invoke.
 *
 * Only an Invoke this account signs itself changes anything; every other
 * transaction passes untouched. The Invoke carries two HookParameters:
 *
 *   KEY  32 bytes  the state key to write (escape.c's KEY)
 *   VAL   1 byte   01 turns it on, 00 turns it off (the entry is deleted)
 *
 * The state lands in this hook's namespace, which escape.c is given as NS.
 * One key can serve as a global switch for every protected account, or one
 * key per account (for example its account id, zero padded) to sweep just one.
 *
 * Install: HookOn Invoke only, HookCanEmit nothing.
 * Build: ./build.sh
 */

#include "hookapi.h"

#define P(x) ((uint32_t)(x))
#define OUT(msg, code) accept(P(msg), sizeof(msg) - 1, (code))

static uint8_t self[20];
static uint8_t sender[20];
static uint8_t key[32];
static uint8_t val[1];

int64_t
hook(uint32_t reserved)
{
    _g(1, 1);

    hook_account(P(self), 20);
    otxn_field(P(sender), 20, sfAccount);
    if (otxn_type() != ttINVOKE ||
        UINT64_FROM_BUF(self) != UINT64_FROM_BUF(sender) ||
        UINT64_FROM_BUF(self + 8) != UINT64_FROM_BUF(sender + 8) ||
        UINT32_FROM_BUF(self + 16) != UINT32_FROM_BUF(sender + 16))
        return OUT("switch: pass", 0);

    if (otxn_param(P(key), 32, P("KEY"), 3) != 32 ||
        otxn_param(P(val), 1, P("VAL"), 3) != 1)
        return OUT("switch: pass", 0);

    // A zero value deletes the entry rather than storing a zero.
    if (state_set(val[0] ? P(val) : 0, val[0] ? 1 : 0, P(key), 32) < 0)
    {
        static const char FAIL[] = "switch: state_set failed";
        return rollback(P(FAIL), sizeof(FAIL) - 1, 1);
    }

    return val[0] ? OUT("switch: on", 1) : OUT("switch: off", 2);
}
