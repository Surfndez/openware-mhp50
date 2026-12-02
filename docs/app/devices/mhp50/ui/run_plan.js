/*
 * The plan of the program going, for the main screen's graph: while MEASure? says RUN=PROG with a FILE, that file is
 * read once (MMEMory:DATA?) and planned as the plate plans the chart of a run (gcode.js planOf()), from the run's start,
 * which is ELAPSED seconds before the poll, and from the plate's temperature then when the link's history reaches back
 * to it (25 C otherwise). A run of the same file started again is read again. Nothing is drawn outside a program.
 */

import { check, maxDcOf } from '../gcode.js';
import { RUN, cmd } from '../protocol.js';

const NEW_RUN_MS = 5000;                /* a start this far from the one known is another run */
const NEAR_MS = 5000;                   /* a reading of the history this close to the start gives its temperature */
const RETRY_MS = 10000;                 /* a read that failed is tried again this long after */
const ROOM_DC = 250;

export function createRunPlan(link) {
    const ls = link.state;
    let file = null;
    let startT = null;                  /* performance.now() ms of the run's start */
    let points = null;                  /* [{ t, v (C), wait }] once read and planned */
    let reading = false;
    let failedAt = -Infinity;
    let seq = 0;                        /* counts the runs seen: a read of an older one is dropped */

    /* The plate's temperature at the run's start, 0.1 C, as the history has it. */
    function startDcAt(t) {
        let best = null;

        for (const s of ls.history) {
            if (!s.gap && s.temp !== null && Math.abs(s.t - t) <= NEAR_MS && (best === null || Math.abs(s.t - t) < Math.abs(best.t - t))) {
                best = s;
            }
        }
        return best === null ? ROOM_DC : Math.round(best.temp * 10);
    }

    async function read(run, now) {
        reading = true;
        try {
            const bytes = await link.query(cmd.read(file));
            const r = check(bytes, { startDc: startDcAt(startT), maxDc: maxDcOf(ls.st?.module), collect: false });

            if (run === seq) {
                points = r.parsed.ok ? r.plan.points.map((p) => ({ t: startT + p.t, v: p.v / 10, wait: p.wait })) : [];
            }
        } catch {
            failedAt = now;
        }
        reading = false;
    }

    return {
        /* The plan to draw at now (performance.now() ms): [{ t, v, wait }], or null when there is none. */
        update(now) {
            const st = ls.st;

            if (!ls.linked || st === null || st.run !== RUN.PROG || !st.file) {
                if (st !== null && st.run !== RUN.PROG) {
                    file = null;
                    points = null;
                }
                return points;
            }
            /* ELAPSED is of the last poll, whose reading the history ends with */
            const polled = ls.history.findLast((s) => !s.gap)?.t ?? now;
            const start = polled - st.elapsed * 1000;

            if (st.file !== file || startT === null || Math.abs(start - startT) > NEW_RUN_MS) {
                file = st.file;
                startT = start;
                points = null;
                failedAt = -Infinity;
                seq++;
            }
            if (points === null && !reading && now - failedAt >= RETRY_MS) {
                read(seq, now);
            }
            return points;
        },
    };
}
