/*
 * The graph page of the main screen: the plate's temperature as a solid white line and the setpoint as a cyan dashed
 * one, as the glass draws fact and plan (docs/UI.md 4), and the watts the plate took as a comb at the bottom, the
 * watts of a full tooth written at the right (the input's most, or more if the plate took more), from
 * every MEASure? since the link first came up (link.js state.history) over the time from then to now, at least a minute
 * so that the first readings do not stretch across the page. While a program goes, its plan (run_plan.js) is drawn
 * beside them as a fainter dotted cyan line from the run's start, and the page spans the whole of it, as the glass
 * keeps the whole plan in view. scaleOf() and series() are the drawing of one line on a scale, whatever the line is.
 */

import { W, CYAN, DARK, GREY, capHeight, dots, el, rect, text, textWidth } from './svg.js';

export const GRAPH_H = 156;
const X0 = 36;
const X1 = W - 40;                      /* room at the right for the watts of a full tooth, "140W" */
const Y0 = 10;
const Y1 = 126;
const MIN_SPAN_MS = 60000;
const COMB_SHARE = 0.35;                /* the comb at the watts the input gives at most: this share of the height */
const COMB_STEP = 3;                    /* a tooth every 3 px, the highest watts in its time */
const FACT = '#f0f0f0';

function clamp(v, lo, hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

/* The scale of the plot: times t0..t1 (performance.now() ms) across, values lo..hi up. */
export function scaleOf(t0, t1, lo, hi) {
    return {
        t0, t1, lo, hi,
        x: (t) => X0 + (t - t0) * (X1 - X0) / (t1 - t0),
        y: (v) => Y1 - (clamp(v, lo, hi) - lo) * (Y1 - Y0) / (hi - lo),
    };
}

/* A line through points [{ t, v }] on scale, broken where v is null, at most a point a pixel; attrs its stroke. */
export function series(points, scale, attrs) {
    const out = [];
    let run = [];
    let lastX = -Infinity;
    const flush = () => {
        if (run.length > 1) {
            out.push(el('polyline', { points: run.join(' '), fill: 'none', 'stroke-linejoin': 'round', ...attrs }));
        }
        run = [];
        lastX = -Infinity;
    };

    points.forEach((p, i) => {
        if (p.v === null || p.v === undefined) {
            flush();
            return;
        }
        const x = scale.x(p.t);
        const next = points[i + 1];

        if (x - lastX < 1 && next && next.v !== null && next.v !== undefined) {
            return;
        }
        run.push(`${x.toFixed(1)},${scale.y(p.v).toFixed(1)}`);
        lastX = x;
    });
    flush();
    return out;
}

/* How long ago, in words: "40 s ago", "12 min ago". */
function ago(ms) {
    const s = Math.round(ms / 1000);

    return s < 100 ? `${s} s ago` : `${Math.round(s / 60)} min ago`;
}

/* The grid of the temperatures lo..hi: a dotted line every step with its number at the left. */
function grid(lo, hi, scale) {
    const step = hi - lo <= 200 ? 50 : 100;
    const out = [];

    for (let v = lo + step; v < hi; v += step) {
        const y = scale.y(v);

        out.push(dots(X0, X1, y, 8, GREY, 1.5), text(X0 - 6, y - capHeight(13) / 2, String(v), 13, GREY, 'end'));
    }
    return out;
}

/*
 * The time axis: a mark every minute (5, 15, 60 on longer spans) back from now; "now" under the newest reading and,
 * where there is room, how long ago the oldest was at the left edge.
 */
function timeAxis(scale, now) {
    const span = now - scale.t0;
    const minute = 60000;
    const every = span <= 10 * minute ? minute : span <= 60 * minute ? 5 * minute
        : span <= 180 * minute ? 15 * minute : 60 * minute;
    const nowX = Math.max(scale.x(now), X0 + textWidth('now', 13));
    const left = ago(span);
    const out = [];

    for (let t = now; t >= scale.t0; t -= every) {
        out.push(rect(scale.x(t) - 1.5, Y1 + 3, 3, 3, { fill: GREY }));
    }
    out.push(text(nowX, Y1 + 12, 'now', 13, GREY, 'end'));
    if (nowX - textWidth('now', 13) - X0 >= textWidth(left, 13) + 12) {
        out.push(text(X0, Y1 + 12, left, 13, GREY));
    }
    return out;
}

/* The plan [{ t, v, wait }] as one line on scale, its upright steps kept (series() would thin them away). */
function planLine(plan, scale) {
    const points = plan.map((p) => `${scale.x(p.t).toFixed(1)},${scale.y(p.v).toFixed(1)}`).join(' ');

    return el('polyline', {
        points, fill: 'none', stroke: CYAN, 'stroke-opacity': 0.6, 'stroke-width': 2, 'stroke-dasharray': '2 3',
        'stroke-linejoin': 'round',
    });
}

/* Draws the page into svg from the link's state, now being performance.now(); plan the program's, or null. */
export function drawGraph(svg, ls, now, plan = null) {
    const hist = ls.history;
    const out = [rect(0, 0, W, GRAPH_H, { fill: DARK })];

    if (!hist.some((s) => !s.gap)) {
        const scale = scaleOf(0, 1, 0, 300);

        out.push(...grid(0, 300, scale));
        out.push(rect(60, (Y0 + Y1) / 2 - 22, W - 120, 44, { fill: DARK }));
        out.push(text(W / 2, (Y0 + Y1) / 2 - capHeight(20) / 2, 'waiting for data', 20, CYAN, 'middle'));
        svg.replaceChildren(...out);
        return;
    }
    const drawn = plan !== null && plan.length > 1;
    const t0 = drawn ? Math.min(hist[0].t, plan[0].t) : hist[0].t;
    const t1 = Math.max(now, t0 + MIN_SPAN_MS, drawn ? plan.at(-1).t : 0);
    let top = 100;
    let watts = 10;

    for (const s of hist) {
        if (!s.gap) {
            top = Math.max(top, s.temp ?? 0, s.setpoint ?? 0);
            watts = Math.max(watts, s.available, s.power);
        }
    }
    for (const p of drawn ? plan : []) {
        top = Math.max(top, p.v);
    }
    const hi = Math.ceil(top * 1.1 / 50) * 50;
    const scale = scaleOf(t0, t1, 0, hi);

    out.push(...grid(0, hi, scale), ...timeAxis(scale, now));
    /* the comb */
    const teeth = new Map();

    for (const s of hist) {
        if (!s.gap && s.power > 0) {
            const k = Math.floor((scale.x(s.t) - X0) / COMB_STEP);

            teeth.set(k, Math.max(teeth.get(k) ?? 0, s.power));
        }
    }
    for (const [k, w] of teeth) {
        const h = w / watts * (Y1 - Y0) * COMB_SHARE;

        out.push(rect(X0 + k * COMB_STEP, Y1 - h, COMB_STEP - 1, h, { fill: CYAN, 'fill-opacity': 0.4 }));
    }
    /* the comb has no grid of its own: the watts a full tooth stands for, at the right against its height, so it is
       not read off the temperatures */
    const full = Y1 - (Y1 - Y0) * COMB_SHARE;

    out.push(text(X1 + 4, full - capHeight(13) / 2, `${Math.round(watts)}W`, 13, CYAN));
    /* the plan, the setpoint, then the temperature over them */
    const pick = (key) => hist.map((s) => ({ t: s.t, v: s.gap ? null : s[key] }));

    if (drawn) {
        out.push(planLine(plan, scale));
    }
    out.push(...series(pick('setpoint'), scale, { stroke: CYAN, 'stroke-width': 2.5, 'stroke-dasharray': '5 4' }));
    out.push(...series(pick('temp'), scale, { stroke: FACT, 'stroke-width': 3 }));
    svg.replaceChildren(...out);
}
