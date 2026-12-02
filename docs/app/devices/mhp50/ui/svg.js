/*
 * Drawing helpers of the panels: the colours (the iron app's yellow band and cyan body, and the plate's own red for a
 * hot plate and a fault, green for a run done, grey for the power available), SVG elements, text in the panels'
 * monospace font placed by the top of its capitals, and the plate's pictures (fw/app/screen.c) as pixels.
 */

export const W = 360;                   /* the panels, CSS px at a 360 px wide phone */
export const YELLOW = '#ffdc28';
export const CYAN = '#46c8ff';
export const RED = '#ff4d3d';
export const GREEN = '#4ee06a';
export const GREY = '#8a8a8a';
export const DARK = '#080808';

const NS = 'http://www.w3.org/2000/svg';
const ADVANCE = 0.6;                    /* a monospace font's advance, em */
const CAP = 0.72;                       /* its capital and digit height, em */

export function el(tag, attrs = {}, children = []) {
    const e = document.createElementNS(NS, tag);

    for (const [k, v] of Object.entries(attrs)) {
        if (v !== null && v !== undefined) {
            e.setAttribute(k, v);
        }
    }
    e.append(...children);
    return e;
}

export function textWidth(s, size) {
    return s.length * size * ADVANCE;
}

export function capHeight(size) {
    return size * CAP;
}

/* The largest font size up to size at which s takes at most width. */
export function fitSize(s, size, width) {
    return s.length === 0 ? size : Math.min(size, width / (s.length * ADVANCE));
}

/*
 * Text s with the top of its capitals and digits at top; anchor start, middle or end. It is drawn exactly as wide as
 * textWidth() says, whatever monospace font the phone has (their advances differ by a tenth), so the layout holds.
 */
export function text(x, top, s, size, fill, anchor = 'start') {
    return el('text', {
        x, y: top + size * CAP, 'font-size': size, fill, 'text-anchor': anchor,
        textLength: s.length !== 0 ? textWidth(s, size) : null,
        lengthAdjust: s.length !== 0 ? 'spacingAndGlyphs' : null,
    }, [s]);
}

export function rect(x, y, w, h, attrs) {
    return el('rect', { x, y, width: w, height: h, ...attrs });
}

export function line(x1, y1, x2, y2, stroke, width, attrs = {}) {
    return el('line', { x1, y1, x2, y2, stroke, 'stroke-width': width, ...attrs });
}

/* A row of dots from x0 to x1 on row y, one every step. */
export function dots(x0, x1, y, step, fill = CYAN, size = 2.5) {
    return line(x0, y, x1, y, fill, size, { 'stroke-dasharray': `${size} ${step - size}` });
}

/*
 * The pictures: width and rows, bit i of a row its column i. heat, usb and plug are the plate's own before its watts
 * (fw/app/screen.c power_heat_bits, power_usb_bits, power_plug_bits); arrowR the setpoint's and deg the degree sign,
 * as in the iron app.
 */
const ICONS = {
    heat: [8, [0x49, 0x92, 0x92, 0x49, 0x49, 0x92, 0x92, 0x49, 0x00, 0xFF, 0xFF]],
    usb: [8, [0x08, 0x1C, 0xC8, 0xC8, 0x68, 0x38, 0x0B, 0x0F, 0x08, 0x1C, 0x1C]],
    plug: [8, [0x24, 0x24, 0xFF, 0xFF, 0xFF, 0x7E, 0x3C, 0x18, 0x18, 0x18, 0x18]],
    arrowR: [3, [0x001, 0x003, 0x007, 0x003, 0x001]],
    deg: [4, [0x006, 0x009, 0x009, 0x006]],
};

export function iconSize(name, px) {
    const [w, rows] = ICONS[name];

    return { w: w * px, h: rows.length * px };
}

/* The picture with its top left at x, y, each pixel px square. */
export function icon(name, x, y, px, fill) {
    const [w, rows] = ICONS[name];
    let d = '';

    rows.forEach((bits, r) => {
        for (let c = 0; c < w; c++) {
            if ((bits >> c) & 1) {
                let end = c;

                while (end + 1 < w && (bits >> (end + 1)) & 1) {
                    end++;
                }
                d += `M${x + c * px} ${y + r * px}h${(end - c + 1) * px}v${px}h${-(end - c + 1) * px}z`;
                c = end;
            }
        }
    });
    return el('path', { d, fill });
}
