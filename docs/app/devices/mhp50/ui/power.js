/*
 * The power page of the main screen: the input the plate heats from, its voltage, the USB-PD contract and the
 * capabilities the source sent last (PD?), each PDO in the words of the iron's PD page (protocol.js
 * formatPdo()).
 */

import { INPUT_NAMES, formatMilli, formatPdo } from '../protocol.js';
import { W, CYAN, DARK, GREY, capHeight, rect, text, textWidth } from './svg.js';

export const POWER_H = 156;
const ROW = 18;                         /* the rows' font size */
const ROW_TOPS = [10, 34, 58];
const CHIP = 14;                        /* the PDOs' font size */
const CHIP_H = 22;
const CHIP_PAD = 6;
const CHIP_GAP = 6;

/* A PDO in a box, its top left at x, y. */
function chip(x, y, s) {
    const w = textWidth(s, CHIP) + 2 * CHIP_PAD;

    return [
        rect(x + 0.75, y + 0.75, w - 1.5, CHIP_H - 1.5, { fill: 'none', stroke: CYAN, 'stroke-width': 1.5, rx: 5 }),
        text(x + CHIP_PAD, y + (CHIP_H - capHeight(CHIP)) / 2, s, CHIP, CYAN),
    ];
}

/* Draws the page into svg from the link's state. */
export function drawPower(svg, ls) {
    const out = [rect(0, 0, W, POWER_H, { fill: DARK })];
    const st = ls.st;

    if (!ls.linked || st === null) {
        out.push(text(W / 2, POWER_H / 2 - capHeight(20) / 2, 'waiting for data', 20, CYAN, 'middle'));
        svg.replaceChildren(...out);
        return;
    }
    const pd = ls.pd;
    const rows = [
        ['Input', INPUT_NAMES[st.input] ?? st.input],
        ['Voltage', `${formatMilli(st.vin)} V`],
        ['PD contract', pd === null ? '...' : pd.mv !== 0 ? `${formatMilli(pd.mv)}V ${formatMilli(pd.ma)}A` : 'none'],
    ];

    rows.forEach(([label, value], i) => {
        out.push(text(10, ROW_TOPS[i], label, ROW, GREY), text(W - 10, ROW_TOPS[i], value, ROW, CYAN, 'end'));
    });
    const capsTop = 84;

    out.push(text(10, capsTop, 'Source offers', 14, GREY));
    if (pd === null || pd.pdos.length === 0) {
        out.push(text(W - 10, capsTop, pd === null ? '...' : 'nothing received', 14, CYAN, 'end'));
    } else {
        let x = 10;
        let y = capsTop + 18;

        for (const s of pd.pdos.map(formatPdo)) {
            const w = textWidth(s, CHIP) + 2 * CHIP_PAD;

            if (x + w > W - 10 && x > 10) {
                x = 10;
                y += CHIP_H + 6;
            }
            out.push(...chip(x, y, s));
            x += w + CHIP_GAP;
        }
    }
    svg.replaceChildren(...out);
}
