/*
 * The editor's chart of a program: the setpoint over the planned time as the plate plans it (gcode.js planOf()), from
 * the temperature the run would start at. A ramp is a slope, a jump and a hold's jump an upright step, the drop to the
 * temperature of a K201 dashed, because the plate waits there for as long as the cooling takes. When a step asks for
 * more than the module takes, its limit is drawn red. The run takes longer than this whenever the plate lags behind
 * a step (fw/app/profile.h), so the time is a promise of no sooner.
 */

import { W, CYAN, DARK, GREY, RED, capHeight, dots, el, rect, text, textWidth } from './svg.js';

export const PLAN_H = 150;
const X0 = 36;
const X1 = W - 10;
const Y0 = 10;
const Y1 = 124;
const MIN_MS = 60000;                   /* a program shorter than a minute still spreads over one */

/* ms as "6:05", or "1:03:00" from an hour. */
export function clockText(ms) {
    const s = Math.round(ms / 1000);
    const hh = Math.floor(s / 3600);
    const mm = Math.floor((s % 3600) / 60);
    const ss = String(s % 60).padStart(2, '0');

    return hh > 0 ? `${hh}:${String(mm).padStart(2, '0')}:${ss}` : `${mm}:${ss}`;
}

/* Draws the plan of a (program.js analyse()) into svg; limitDc is the highest setpoint the run takes, 0.1 C. */
export function drawPlan(svg, a, limitDc) {
    const plan = a.plan;
    const points = plan.points;
    const total = Math.max(plan.totalMs, MIN_MS);
    const tooHot = plan.tooHot.some((p) => p.target > limitDc);
    const top = Math.max(100, plan.peak / 10, points[0].v / 10, tooHot ? limitDc / 10 : 0);
    const hi = Math.ceil(top * 1.1 / 50) * 50;
    const x = (t) => X0 + Math.min(t, total) * (X1 - X0) / total;
    const y = (v) => Y1 - Math.max(0, Math.min(hi, v / 10)) * (Y1 - Y0) / hi;
    const out = [rect(0, 0, W, PLAN_H, { fill: DARK })];
    const step = hi <= 200 ? 50 : 100;

    for (let v = step; v < hi; v += step) {
        out.push(dots(X0, X1, y(v * 10), 8, GREY, 1.5), text(X0 - 6, y(v * 10) - capHeight(13) / 2, String(v), 13, GREY, 'end'));
    }
    /* the time: a mark a minute (5, 15 or 60 on longer programs), 0 at the left, the planned length at the right */
    const minute = 60000;
    const every = total <= 10 * minute ? minute : total <= 60 * minute ? 5 * minute
        : total <= 180 * minute ? 15 * minute : 60 * minute;

    for (let t = 0; t <= total; t += every) {
        out.push(rect(x(t) - 1.5, Y1 + 3, 3, 3, { fill: GREY }));
    }
    out.push(text(X0, Y1 + 12, '0', 13, GREY), text(X1, Y1 + 12, clockText(plan.totalMs), 13, GREY, 'end'));
    if (tooHot) {
        /* the limit's number over a patch of the background, so a grid line just above does not run through it */
        const label = String(limitDc / 10);
        const top = y(limitDc) - 4 - capHeight(12);

        out.push(dots(X0, X1, y(limitDc), 6, RED, 2),
            rect(X0 + 1, top - 3, textWidth(label, 12) + 6, capHeight(12) + 4, { fill: DARK }),
            text(X0 + 4, top, label, 12, RED));
    }
    if (a.parsed.profile.steps.length === 0) {
        out.push(text(W / 2, (Y0 + Y1) / 2 - capHeight(18) / 2, 'no steps yet', 18, CYAN, 'middle'));
        svg.replaceChildren(...out);
        return;
    }
    /* the plan: solid runs, the drops of the waits dashed */
    let run = [];
    const flush = () => {
        if (run.length > 1) {
            out.push(el('polyline', { points: run.join(' '), fill: 'none', stroke: CYAN, 'stroke-width': 3,
                'stroke-linejoin': 'round' }));
        }
        run = [];
    };
    const at = (p) => `${x(p.t).toFixed(1)},${y(p.v).toFixed(1)}`;

    points.forEach((p, i) => {
        if (p.wait && i > 0) {
            flush();
            out.push(el('line', { x1: x(p.t), y1: y(points[i - 1].v), x2: x(p.t), y2: y(p.v), stroke: CYAN,
                'stroke-width': 2, 'stroke-dasharray': '4 4' }));
        }
        run.push(at(p));
    });
    flush();
    svg.replaceChildren(...out);
}
