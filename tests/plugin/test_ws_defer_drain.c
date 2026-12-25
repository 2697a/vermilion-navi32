// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nvmtl_cd_handoff.h"

/* Minimal faithful harness of Metal48R nvcd_retry_locked + VBL-anchored catch-up drain state machine */
typedef struct {
    int defer_drain_off;
    uint32_t consec_deferred;
    int parked_catchup_held;
    uint64_t parked_hold_until;
    uint64_t last_vbl_num, last_latch_ns, vbl_ns;
    uint64_t vbl_cand_ns, last_hold_ns, sched_gen, sched_delay;
    int scheduled;
    uint64_t drain_hits, drain_timeouts;
    nvcd_frame parked;
    uint32_t pending_slot;
    uint32_t front_slot;
    uint64_t presents;
    uint64_t coalesced;
    uint64_t last_present_seq;
} sim_t;

static void update_vbl(sim_t *s, uint64_t frame_count, uint64_t last_latch_ns) {
    if (last_latch_ns && frame_count) {
        if (s->last_latch_ns && frame_count == s->last_vbl_num + 1 && last_latch_ns > s->last_latch_ns) {
            const uint64_t dt = last_latch_ns - s->last_latch_ns;
            if (dt >= 6000000ull && dt <= 20000000ull) {
                if (!s->vbl_ns) {
                    s->vbl_ns = dt;
                    s->vbl_cand_ns = 0;
                } else if (dt >= (s->vbl_ns * 4ull) / 5ull && dt <= (s->vbl_ns * 6ull) / 5ull) {
                    s->vbl_ns = (s->vbl_ns * 3ull + dt) / 4ull;
                    s->vbl_cand_ns = 0;
                } else if (s->vbl_cand_ns && dt >= (s->vbl_cand_ns * 9ull) / 10ull && dt <= (s->vbl_cand_ns * 11ull) / 10ull) {
                    s->vbl_ns = (s->vbl_cand_ns + dt) / 2ull;
                    s->vbl_cand_ns = 0;
                } else {
                    s->vbl_cand_ns = dt;
                }
            }
        }
        if (last_latch_ns != s->last_latch_ns || frame_count != s->last_vbl_num) {
            s->last_vbl_num = frame_count;
            s->last_latch_ns = last_latch_ns;
        }
    }
}

static void schedule_delay(sim_t *s, uint64_t delay_ns) {
    if (delay_ns < 200000ull) delay_ns = 200000ull;
    if (s->scheduled && delay_ns >= s->sched_delay) return;
    s->scheduled = 1;
    s->sched_delay = delay_ns;
    s->sched_gen++;
}

static void cancel_parked(sim_t *s, unsigned why) {
    s->parked_catchup_held = 0;
    s->parked_hold_until = 0;
    s->scheduled = 0;
    s->sched_delay = 0;
    s->sched_gen++;
    if (why == NVCD_RESET) {
        s->consec_deferred = 0;
        s->last_vbl_num = 0;
        s->last_latch_ns = 0;
        s->vbl_ns = 0;
        s->vbl_cand_ns = 0;
        s->last_hold_ns = 0;
    }
    if (!s->parked.seq) return;
    if (why == NVCD_COALESCED) s->coalesced++;
    s->parked.seq = 0;
}

static int do_present(sim_t *s, uint64_t seq, uint32_t slot) {
    /* Hardware invariant: NEVER replace an active pending flip */
    assert(s->pending_slot == UINT32_MAX);
    s->pending_slot = slot;
    s->presents++;
    s->last_present_seq = seq;
    return 0;
}

/* Returns: 0 = flipped, 1 = deferred/held */
static int submit_frame(sim_t *s, uint64_t seq, uint32_t slot, uint64_t now_t) {
    unsigned act = nvcd_slot_action(s->front_slot, s->pending_slot, slot, 1, 4u, 0);
    if (act == NVCD_DEFER) {
        cancel_parked(s, NVCD_COALESCED);
        s->consec_deferred++;
        s->parked.seq = seq;
        s->parked.slot = slot;
        s->parked.ready = now_t;
        s->parked.deferred = 1;
        return 1;
    }
    assert(act == NVCD_OK);
    int drained = (s->parked.seq && s->parked_catchup_held);
    cancel_parked(s, NVCD_COALESCED);
    s->consec_deferred = 0;
    if (drained) s->drain_hits++;
    do_present(s, seq, slot);
    return 0;
}

/* Returns: 0 = flipped parked, 1 = still waiting/holding, 2 = nothing parked */
static int retry_tick(sim_t *s, uint64_t now_t, uint64_t st_last_latch_ns) {
    if (!s->parked.seq) return 2;
    unsigned act = nvcd_slot_action(s->front_slot, s->pending_slot, s->parked.slot, 1, 4u,
                                    (now_t - s->parked.ready) >= 16000000ull);
    if (act == NVCD_DEFER) {
        schedule_delay(s, 200000ull);
        return 1;
    }
    assert(act == NVCD_OK);
    if (!s->defer_drain_off && s->consec_deferred >= 2 &&
        s->vbl_ns >= 7500000ull && s->vbl_ns <= 20000000ull &&
        now_t >= s->parked.ready && (now_t - s->parked.ready) < 14500000ull) {
        if (!s->parked_catchup_held) {
            const uint64_t margin_ns = 1400000ull;
            const uint64_t vbl_base = (st_last_latch_ns && st_last_latch_ns <= now_t &&
                                       (now_t - st_last_latch_ns) < 1000000ull)
                                      ? st_last_latch_ns : now_t;
            uint64_t hold_ns = (s->vbl_ns > margin_ns) ? (s->vbl_ns - margin_ns) : ((s->vbl_ns * 80ull) / 100ull);
            if (hold_ns > 13000000ull) hold_ns = 13000000ull;
            uint64_t deadline = vbl_base + hold_ns;
            const uint64_t max_age_deadline = s->parked.ready + 14500000ull;
            if (deadline > max_age_deadline) deadline = max_age_deadline;
            if (deadline > now_t + 200000ull) {
                s->parked_catchup_held = 1;
                s->parked_hold_until = deadline;
                s->last_hold_ns = deadline - now_t;
                schedule_delay(s, deadline - now_t);
                return 1;
            }
        } else if (now_t < s->parked_hold_until) {
            schedule_delay(s, s->parked_hold_until - now_t);
            return 1;
        } else {
            s->drain_timeouts++;
        }
    }
    s->parked_catchup_held = 0;
    s->parked_hold_until = 0;
    uint64_t seq = s->parked.seq;
    uint32_t slot = s->parked.slot;
    s->parked.seq = 0;
    do_present(s, seq, slot);
    return 0;
}

int main(void) {
    /* Case 1: Normal 100 Hz (no defer) -> flips immediately */
    {
        sim_t s = { .pending_slot = UINT32_MAX, .front_slot = 0 };
        update_vbl(&s, 100, 1000000000ull);
        update_vbl(&s, 101, 1010000000ull);
        assert(s.vbl_ns == 10000000ull);
        assert(submit_frame(&s, 1, 1, 1016800000ull) == 0);
        assert(s.consec_deferred == 0);
        assert(s.presents == 1);
    }

    /* Case 2: Real 100 Hz Fullscreen Space-switch phase (ready at VBL + 6.8 ms) ->
       drains on frame #2 (drain_hits == 1, coalesced == 2), then frames #3..#8 all flip immediately (def=0). */
    {
        sim_t s = { .pending_slot = 1, .front_slot = 0 };
        update_vbl(&s, 200, 2000000000ull);
        update_vbl(&s, 201, 2010000000ull);
        assert(s.vbl_ns == 10000000ull);

        /* Frame 10 defers at VBL_201 + 6.8ms */
        assert(submit_frame(&s, 10, 2, 2016800000ull) == 1);
        assert(s.consec_deferred == 1);
        /* Frame 11 arrives late before latch, coalesces 10 -> consec_deferred == 2 */
        assert(submit_frame(&s, 11, 2, 2019800000ull) == 1);
        assert(s.consec_deferred == 2);
        assert(s.coalesced == 1);

        /* VBL 202 latches pending=1 at 2020000000 */
        s.front_slot = 1;
        s.pending_slot = UINT32_MAX;
        update_vbl(&s, 202, 2020000000ull);

        /* retry_tick at +0.2ms anchors hold to last_latch_ns + 8.6ms = 2028600000 */
        uint64_t prev_gen = s.sched_gen;
        assert(retry_tick(&s, 2020200000ull, 2020000000ull) == 1);
        assert(s.parked_catchup_held == 1);
        assert(s.parked_hold_until == 2028600000ull);
        assert(s.pending_slot == UINT32_MAX);
        assert(s.sched_gen == prev_gen + 1);
        assert(s.sched_delay == 8400000ull);

        /* Fresh frame 12 arrives at VBL_202 + 6.8ms: drains parked 11, orphans timer, flips immediately! */
        uint64_t held_gen = s.sched_gen;
        assert(submit_frame(&s, 12, 0, 2026800000ull) == 0);
        assert(s.drain_hits == 1);
        assert(s.consec_deferred == 0);
        assert(s.coalesced == 2);
        assert(s.last_present_seq == 12);
        assert(s.pending_slot == 0);
        assert(s.sched_gen > held_gen);
        assert(s.scheduled == 0);

        /* Frames #3..#8 (seq 13..18) all arrive at VBL_k + 6.8ms after VBL latches -> def=0! */
        for (uint64_t i = 0; i < 6; i++) {
            uint64_t vbl_num = 203 + i;
            uint64_t vbl_ns = 2030000000ull + i * 10000000ull;
            s.front_slot = s.pending_slot;
            s.pending_slot = UINT32_MAX;
            update_vbl(&s, vbl_num, vbl_ns);
            uint32_t next_slot = (s.front_slot + 1) % 3;
            assert(submit_frame(&s, 13 + i, next_slot, vbl_ns + 6800000ull) == 0);
            assert(s.consec_deferred == 0);
        }
        assert(s.drain_timeouts == 0);
    }

    /* Case 3: Real 100 Hz Desktop Space-switch phase (ready at VBL + 8.3ms) ->
       still lands inside VBL + 8.6ms deadline (0.3ms spare) and drains cleanly. */
    {
        sim_t s = { .pending_slot = 1, .front_slot = 0 };
        update_vbl(&s, 300, 3000000000ull);
        update_vbl(&s, 301, 3010000000ull);
        assert(submit_frame(&s, 20, 2, 3018300000ull) == 1);
        assert(submit_frame(&s, 21, 2, 3019900000ull) == 1);
        s.front_slot = 1;
        s.pending_slot = UINT32_MAX;
        update_vbl(&s, 302, 3020000000ull);

        assert(retry_tick(&s, 3020200000ull, 3020000000ull) == 1);
        assert(s.parked_hold_until == 3028600000ull);
        assert(submit_frame(&s, 22, 0, 3028300000ull) == 0);
        assert(s.drain_hits == 1);
        assert(s.coalesced == 2);
        assert(s.last_present_seq == 22);
    }

    /* Case 4: Animation stops during hold -> flips final parked frame at VBL + 8.6ms (1.4ms before VBL_{k+1}),
       zero dropped frames, drain_timeouts == 1. */
    {
        sim_t s = { .pending_slot = 1, .front_slot = 0 };
        update_vbl(&s, 400, 4000000000ull);
        update_vbl(&s, 401, 4010000000ull);
        assert(submit_frame(&s, 30, 2, 4016800000ull) == 1);
        assert(submit_frame(&s, 31, 2, 4019800000ull) == 1);
        s.front_slot = 1;
        s.pending_slot = UINT32_MAX;
        update_vbl(&s, 402, 4020000000ull);

        assert(retry_tick(&s, 4020200000ull, 4020000000ull) == 1);
        assert(retry_tick(&s, 4028599999ull, 4020000000ull) == 1);
        assert(retry_tick(&s, 4028600000ull, 4020000000ull) == 0);
        assert(s.drain_timeouts == 1);
        assert(s.last_present_seq == 31);
        assert(s.pending_slot == 2);
    }

    /* Case 5: Early-ready parked frame (ready = VBL_prev + 1.5ms) ->
       max_age_deadline (ready + 14.5ms) caps hold so now_t - ready never reaches 16ms. */
    {
        sim_t s = { .pending_slot = 1, .front_slot = 0 };
        update_vbl(&s, 500, 5000000000ull);
        update_vbl(&s, 501, 5010000000ull);
        assert(submit_frame(&s, 40, 2, 5011000000ull) == 1);
        assert(submit_frame(&s, 41, 2, 5011500000ull) == 1); /* ready = 5011.5ms -> max_age = 5026.0ms */
        s.front_slot = 1;
        s.pending_slot = UINT32_MAX;
        update_vbl(&s, 502, 5020000000ull);

        assert(retry_tick(&s, 5020200000ull, 5020000000ull) == 1);
        assert(s.parked_hold_until == 5026000000ull);
        assert(s.parked_hold_until - s.parked.ready == 14500000ull);
        assert(s.parked_hold_until - s.parked.ready < 16000000ull);
        assert(retry_tick(&s, 5025999999ull, 5020000000ull) == 1);
        assert(retry_tick(&s, 5026000000ull, 5020000000ull) == 0);
        assert(s.last_present_seq == 41);
    }

    /* Case 6: Poll-phase outlier rejection (dt = 3.4ms on def=0 -> def=1 transition) ->
       vbl_ns remains 10.0ms. */
    {
        sim_t s = { .pending_slot = UINT32_MAX, .front_slot = 0 };
        update_vbl(&s, 600, 6000000000ull);
        update_vbl(&s, 601, 6010000000ull);
        assert(s.vbl_ns == 10000000ull);
        update_vbl(&s, 602, 6013400000ull); /* 3.4ms outlier (< 6ms) */
        assert(s.vbl_ns == 10000000ull);
        update_vbl(&s, 603, 6020400000ull); /* 7.0ms poll-phase outlier (> 20% off 10ms) */
        assert(s.vbl_ns == 10000000ull);
        assert(s.vbl_cand_ns == 7000000ull);
        update_vbl(&s, 604, 6030400000ull); /* back to 10.0ms -> clears candidate */
        assert(s.vbl_ns == 10000000ull);
        assert(s.vbl_cand_ns == 0);
    }

    /* Case 7: Real refresh-rate change (100 Hz -> 60 Hz, two consecutive 16.67ms samples) ->
       vbl_ns adapts cleanly to 16.67ms. */
    {
        sim_t s = { .pending_slot = UINT32_MAX, .front_slot = 0 };
        update_vbl(&s, 700, 7000000000ull);
        update_vbl(&s, 701, 7010000000ull);
        assert(s.vbl_ns == 10000000ull);
        update_vbl(&s, 702, 7026666667ull);
        assert(s.vbl_ns == 10000000ull); /* first sample only primes candidate */
        assert(s.vbl_cand_ns == 16666667ull);
        update_vbl(&s, 703, 7043333334ull);
        assert(s.vbl_ns == 16666667ull);
        assert(s.vbl_cand_ns == 0);
        /* 60Hz hold caps at 13.0ms */
        assert(submit_frame(&s, 60, 1, 7044000000ull) == 0);
        s.pending_slot = 1;
        assert(submit_frame(&s, 61, 2, 7058000000ull) == 1);
        assert(submit_frame(&s, 62, 2, 7059500000ull) == 1);
        s.front_slot = 1;
        s.pending_slot = UINT32_MAX;
        update_vbl(&s, 704, 7060000001ull);
        assert(retry_tick(&s, 7060200001ull, 7060000001ull) == 1);
        assert(s.parked_hold_until == 7073000001ull); /* 13.0ms cap */
    }

    /* Case 8: High refresh (240 Hz, 4.16ms), kill switch ON, and active pending_slot invariant */
    {
        /* 8a: 240 Hz */
        sim_t s = { .pending_slot = 1, .front_slot = 0 };
        update_vbl(&s, 800, 8000000000ull);
        update_vbl(&s, 801, 8004166666ull);
        assert(s.vbl_ns == 0); /* 4.16ms rejected (< 6ms) */
        assert(submit_frame(&s, 70, 2, 8005000000ull) == 1);
        assert(submit_frame(&s, 71, 2, 8007000000ull) == 1);
        s.front_slot = 1;
        s.pending_slot = UINT32_MAX;
        assert(retry_tick(&s, 8008500000ull, 8008333332ull) == 0);
        assert(s.parked_catchup_held == 0);
        assert(s.last_present_seq == 71);

        /* 8b: Kill switch ON */
        sim_t k = { .defer_drain_off = 1, .pending_slot = 1, .front_slot = 0 };
        update_vbl(&k, 810, 8100000000ull);
        update_vbl(&k, 811, 8110000000ull);
        assert(submit_frame(&k, 80, 2, 8116800000ull) == 1);
        assert(submit_frame(&k, 81, 2, 8119800000ull) == 1);
        k.front_slot = 1;
        k.pending_slot = UINT32_MAX;
        assert(retry_tick(&k, 8120200000ull, 8120000000ull) == 0);
        assert(k.parked_catchup_held == 0);
        assert(k.last_present_seq == 81);

        /* 8c: Hardware pending still active during retry -> NEVER flip */
        sim_t p = { .pending_slot = 1, .front_slot = 0 };
        update_vbl(&p, 820, 8200000000ull);
        update_vbl(&p, 821, 8210000000ull);
        assert(submit_frame(&p, 90, 2, 8216800000ull) == 1);
        assert(submit_frame(&p, 91, 2, 8219800000ull) == 1);
        assert(retry_tick(&p, 8228900000ull, 8220000000ull) == 1);
        assert(p.pending_slot == 1);
        assert(p.presents == 0);
    }

    puts("PASS test_m48r_defer_drain (all 8 cases)");
    return 0;
}
