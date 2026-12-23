/**
 * escape.c - emergency sweep for an account whose keys may be stolen.
 *
 * Installed on the user's account. It watches one hook state entry on another
 * account (the "switch", e.g. kept by an organisation such as onexah.io). While
 * the switch is off the hook does nothing and every transaction passes. When
 * the switch is on:
 *
 *   - every transaction this account sends is rejected (Payment, SetHook,
 *     SetRegularKey, AccountSet, offers, CronSet... all of them), so a thief
 *     holding the seed can neither move funds nor remove this hook;
 *   - every other run (a Cron tick, or any incoming transaction, such as a
 *     1 drop Payment or an Invoke the organisation sends) sweeps the account:
 *     all spendable XAH, and the full balance of each listed token, are
 *     emitted as Payments to the destination fixed at install.
 *
 * The switch only decides WHEN. WHERE is the destination the account owner set
 * at install, so whoever controls the switch can lock and sweep an account
 * but cannot send its funds anywhere else.
 *
 * Limits, by design of the ledger rather than of this file:
 *   - before the switch turns on, a thief with the seed can remove this hook
 *     like the owner can (the two are indistinguishable). The switch protects
 *     accounts the thief has not yet emptied; watch for hooks disappearing.
 *   - once on, the owner is locked out too until the switch is turned off.
 *   - a sweep that lands while an earlier one is still pending fails with a
 *     tec code and costs one fee; nothing is lost.
 *
 * Expiry: the hook guards the account up to UNTIL and no further, so a switch
 * left on by mistake, or an organisation that disappears, cannot lock an
 * account forever. Past UNTIL the hook does nothing (no lock, no sweep). An
 * UNTIL more than a year past the current ledger is a bad setting, and the
 * hook does nothing then either, so a mistyped far-future value never locks
 * anything. Owners renew yearly by updating UNTIL (or reinstalling).
 *
 * Hook parameters (names are ASCII):
 *   DEST  20 bytes  destination account id                       required
 *   TAG    4 bytes  destination tag, big-endian                   optional
 *   UNTIL  4 bytes  guard up to this ledger close time, seconds   required
 *                   since the Ripple epoch (2000-01-01), big-endian;
 *                   at most a year ahead
 *   ORG   20 bytes  account that holds the switch                 required
 *   NS    32 bytes  the switch's namespace (absent: zero ns)      optional
 *   KEY   32 bytes  the switch's state key                        required
 *   T1-T4 40 bytes  a token to sweep: currency (20) + issuer (20) optional
 * A missing required parameter leaves the hook inert (it fails open).
 *
 * The switch is on when its state entry exists and holds a non-zero value
 * (01, or a uint64 1 in either byte order). Absent, empty or zero is off.
 *
 * Install:
 *   HookOn      every transaction type (all bits cleared, bit 22 SetHook set):
 *               0000000000000000000000000000000000000000000000000000000000400000
 *               so that any outgoing transaction is caught.
 *   HookCanEmit Payment only.
 *   Flags       hsfCOLLECT (4) and AccountSet asfTshCollect (SetFlag 11), when
 *               a Cron schedule (CronSet) should run it: a Cron runs the hook
 *               as a weak party.
 *
 * Build: ./build.sh (docker; the toolchain is in the Dockerfile).
 */

#include "hookapi.h"

#define P(x) ((uint32_t)(x))
#define DETAILS_LEN 116U  // no cbak exported: the narrow sfEmitDetails
#define DROPS_MASK 0x3FFFFFFFFFFFFFFFULL
#define POS_NATIVE 0x4000000000000000ULL

// One year, plus a day for leap years and for the parent ledger's close time
// trailing the clock an install form sets UNTIL from.
#define MAX_AHEAD (366LL * 24 * 60 * 60)

#define BE64(b) UINT64_FROM_BUF(b)
#define BE32(b) UINT32_FROM_BUF(b)
#define SAME20(a, b) \
    (BE64(a) == BE64(b) && BE64((a) + 8) == BE64((b) + 8) && BE32((a) + 16) == BE32((b) + 16))
#define LESS20(a, b)                                                         \
    (BE64(a) < BE64(b) ||                                                    \
     (BE64(a) == BE64(b) &&                                                  \
      (BE64((a) + 8) < BE64((b) + 8) ||                                      \
       (BE64((a) + 8) == BE64((b) + 8) && BE32((a) + 16) < BE32((b) + 16)))))

#define OUT(msg, code) accept(P(msg), sizeof(msg) - 1, (code))

static uint8_t self[20];
static uint8_t sender[20];
static uint8_t dest[20];
static uint8_t tag[4];
static uint8_t until[4];
static uint8_t org[20];
static uint8_t ns[32];
static uint8_t key[32];
static uint8_t kl[34];
static uint8_t tok[4][40];
static int64_t held[4];
static uint8_t txn[340];
static uint8_t hash[32];
static uint8_t *amount_at;
static uint32_t txn_len;

/**
 * Write a Payment from this account to DEST into txn, priced. For a token
 * (t not 0) it carries the amount and a SendMax of the same, as a partial
 * payment, so an issuer's transfer fee cannot make it fail; for XAH the amount
 * is left at zero for the caller to fill in at amount_at. Returns the fee in
 * drops, or a negative number when the blob could not be built or priced.
 *
 * Fields in canonical order (type, then field code).
 */
static inline __attribute__((always_inline)) int64_t
build(uint8_t const *t, int64_t xfl, int has_tag, uint32_t fls)
{
    uint8_t *p = txn;

    *p++ = 0x12U; *p++ = 0; *p++ = 0;                       // TransactionType Payment
    *p++ = 0x22U; *p++ = 0x80U; *p++ = t ? 0x02U : 0; *p++ = 0; *p++ = 0;  // Flags
    *p++ = 0x24U; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0;   // Sequence 0
    if (has_tag)
    {
        *p++ = 0x2EU;                                       // DestinationTag
        *p++ = tag[0]; *p++ = tag[1]; *p++ = tag[2]; *p++ = tag[3];
    }
    *p++ = 0x20U; *p++ = 0x1AU;                             // FirstLedgerSequence
    *p++ = (fls >> 24) & 0xFFU; *p++ = (fls >> 16) & 0xFFU;
    *p++ = (fls >> 8) & 0xFFU; *p++ = fls & 0xFFU;
    uint32_t lls = fls + 4;                                 // xahaud allows < fls + 5
    *p++ = 0x20U; *p++ = 0x1BU;                             // LastLedgerSequence
    *p++ = (lls >> 24) & 0xFFU; *p++ = (lls >> 16) & 0xFFU;
    *p++ = (lls >> 8) & 0xFFU; *p++ = lls & 0xFFU;

    amount_at = p;                                          // Amount
    if (t)
    {
        if (float_sto(P(p), 49, P(t), 20, P(t + 20), 20, xfl, sfAmount) != 49)
            return -1;
        p += 49;
    }
    else
    {
        *p++ = 0x61U;
        UINT64_TO_BUF(p, POS_NATIVE);  // positive zero: a bare 0 does not parse
        p += 8;
    }

    uint8_t *fee_at = p;                                    // Fee
    *p++ = 0x68U;
    UINT64_TO_BUF(p, POS_NATIVE);
    p += 8;

    if (t)                                                  // SendMax
    {
        if (float_sto(P(p), 49, P(t), 20, P(t + 20), 20, xfl, sfSendMax) != 49)
            return -1;
        p += 49;
    }

    *p++ = 0x73U; *p++ = 0x21U;                             // SigningPubKey, 33 zeros
    UINT64_TO_BUF(p, 0); UINT64_TO_BUF(p + 8, 0);
    UINT64_TO_BUF(p + 16, 0); UINT64_TO_BUF(p + 24, 0);
    p[32] = 0;
    p += 33;

    *p++ = 0x81U; *p++ = 0x14U;                             // Account
    UINT64_TO_BUF(p, BE64(self)); UINT64_TO_BUF(p + 8, BE64(self + 8));
    p[16] = self[16]; p[17] = self[17]; p[18] = self[18]; p[19] = self[19];
    p += 20;

    *p++ = 0x83U; *p++ = 0x14U;                             // Destination
    UINT64_TO_BUF(p, BE64(dest)); UINT64_TO_BUF(p + 8, BE64(dest + 8));
    p[16] = dest[16]; p[17] = dest[17]; p[18] = dest[18]; p[19] = dest[19];
    p += 20;

    if (etxn_details(P(p), DETAILS_LEN) != DETAILS_LEN)    // EmitDetails
        return -1;
    p += DETAILS_LEN;

    txn_len = (uint32_t)(p - txn);
    int64_t fee = etxn_fee_base(P(txn), txn_len);
    if (fee < 0)
        return -1;
    UINT64_TO_BUF(fee_at + 1, (uint64_t)fee | POS_NATIVE);
    return fee;
}

int64_t
hook(uint32_t reserved)
{
    _g(1, 1);

    hook_account(P(self), 20);
    otxn_field(P(sender), 20, sfAccount);  // a Cron's is the zero account
    int outgoing = SAME20(self, sender);

    // Our own sweep (or another hook's emission) leaving this account.
    if (outgoing && otxn_generation() > 0)
        return OUT("escape: emitted, pass", 0);

    if (hook_param(P(dest), 20, P("DEST"), 4) != 20 ||
        hook_param(P(org), 20, P("ORG"), 3) != 20 ||
        hook_param(P(key), 32, P("KEY"), 3) != 32 ||
        hook_param(P(until), 4, P("UNTIL"), 5) != 4)
        return OUT("escape: not configured, pass", 1);
    hook_param(P(ns), 32, P("NS"), 2);
    int has_tag = hook_param(P(tag), 4, P("TAG"), 3) == 4;

    int64_t now = ledger_last_time();
    int64_t end = (int64_t)BE32(until);
    if (now > end)
        return OUT("escape: expired, pass", 6);
    if (end - now > MAX_AHEAD)
        return OUT("escape: expiry more than a year ahead, pass", 7);

    // Up to 8 bytes come back as a number, more as TOO_BIG; both are non-zero.
    int64_t sw = state_foreign(0, 0, P(key), 32, P(ns), 32, P(org), 20);
    if (!(sw > 0 || sw == TOO_BIG))
        return OUT("escape: switch off, pass", 0);

    if (outgoing)
    {
        static const char LOCKED[] = "escape: switch on, account locked";
        return rollback(P(LOCKED), sizeof(LOCKED) - 1, otxn_type());
    }

    // ---- sweep ------------------------------------------------------------
    util_keylet(P(kl), 34, KEYLET_ACCOUNT, P(self), 20, 0, 0, 0, 0);
    if (slot_set(P(kl), 34, 1) != 1 || slot_subfield(1, sfBalance, 2) != 2 ||
        slot_subfield(1, sfOwnerCount, 3) != 3)
        return OUT("escape: cannot read account", 2);
    int64_t balance = slot(0, 0, 2);
    int64_t owners = slot(0, 0, 3);

    // The reserve, from the ledger's fee settings: drops fields since XRPFees,
    // the older uint32 fields before it.
    util_keylet(P(kl), 34, KEYLET_FEES, 0, 0, 0, 0, 0, 0);
    if (slot_set(P(kl), 34, 4) != 4)
        return OUT("escape: cannot read fees", 3);
    int64_t base, inc;
    if (slot_subfield(4, sfReserveBaseDrops, 5) == 5 &&
        slot_subfield(4, sfReserveIncrementDrops, 6) == 6)
    {
        base = slot(0, 0, 5) & DROPS_MASK;
        inc = slot(0, 0, 6) & DROPS_MASK;
    }
    else if (
        slot_subfield(4, sfReserveBase, 5) == 5 &&
        slot_subfield(4, sfReserveIncrement, 6) == 6)
    {
        base = slot(0, 0, 5);
        inc = slot(0, 0, 6);
    }
    else
        return OUT("escape: cannot read reserve", 3);
    if (balance < 0 || owners < 0 || base < 0 || inc < 0)
        return OUT("escape: cannot read reserve", 3);

    int64_t spendable = (int64_t)((uint64_t)balance & DROPS_MASK) - base - owners * inc;

    // Tokens with something to sweep. A trust line's Balance is from the low
    // account's side, so it is negated when this account is the high one.
    int n = 0;
    for (int i = 0; GUARD(4), i < 4; ++i)
    {
        uint8_t name[2] = {'T', (uint8_t)('1' + i)};
        uint8_t *t = tok[n];
        if (hook_param(P(t), 40, P(name), 2) != 40)
            continue;
        if (util_keylet(P(kl), 34, KEYLET_LINE, P(self), 20, P(t + 20), 20, P(t), 20) != 34 ||
            slot_set(P(kl), 34, 7) != 7 || slot_subfield(7, sfBalance, 8) != 8)
            continue;
        int64_t x = slot_float(8);
        if (x < 0)
            continue;
        if (!LESS20(self, t + 20))
            x = float_negate(x);
        if (float_compare(x, 0, COMPARE_GREATER) != 1)
            continue;
        held[n++] = x;
    }

    if (n == 0 && spendable <= 0)
        return OUT("escape: switch on, nothing to sweep", 4);

    if (etxn_reserve(n + 1) != n + 1)
        return OUT("escape: cannot reserve emissions", 5);

    uint32_t fls = (uint32_t)ledger_seq() + 1;
    int64_t fees = 0;
    int sent = 0;
    for (int i = 0; GUARD(4), i < n; ++i)
    {
        int64_t f = build(tok[i], held[i], has_tag, fls);
        if (f < 0 || emit(P(hash), 32, P(txn), txn_len) < 0)
            continue;
        fees += f;
        ++sent;
    }

    // XAH last, so it can leave the fees of every token sweep behind.
    int64_t f = build(0, 0, has_tag, fls);
    if (f >= 0)
    {
        int64_t amount = spendable - fees - f;
        if (amount > 0)
        {
            UINT64_TO_BUF(amount_at + 1, (uint64_t)amount | POS_NATIVE);
            if (emit(P(hash), 32, P(txn), txn_len) >= 0)
                ++sent;
        }
    }

    return OUT("escape: switch on, swept", 10 + sent);
}
