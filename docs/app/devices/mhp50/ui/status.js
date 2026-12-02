/*
 * The header of the main screen, what the plate's glass says redrawn for a phone: the band with the title of the
 * plate's screen and, against its right edge, the step of the program going ("4/12") or the module; the plate's
 * temperature large, red above 50 C as on the glass; at its right the setpoint, the watts the plate takes (the heat
 * picture) and the watts its input can give (the USB or plug picture, grey); under it the plate's message bar, both
 * parts. The band glows solid yellow while manual heating is at its temperature, green on the screen of a program
 * done and red on the screen of any other end, as the plate colours them (fw/app/main.c end_run()).
 */

import { MANUAL_TOL_C, RUN } from '../protocol.js';
import {
    W, YELLOW, CYAN, RED, GREEN, GREY, DARK, capHeight, fitSize, icon, iconSize, rect, text, textWidth,
} from './svg.js';

export const STATUS_H = 160;
const BAND = 44;
const BIG = 92;                         /* the temperature's font size */
const ROW = 24;                         /* the font size of the column at its right */
const ROW_TOPS = [56, 81, 106];
const COL_PX = 2;                       /* a pixel of the pictures in the column */
const COL_W = 8 * COL_PX;               /* the pictures' column, as wide as the widest */
const HOT_C = 50;                       /* the glass turns the number red above this */

/* The band's colours: [background, letters]. */
function bandColours(st) {
    if (st?.run === RUN.END) {
        /* the plate's only green end is a program done, whose title is "<name> is done" (main.c run_profile()) */
        return st.title.endsWith(' is done') ? [GREEN, DARK] : [RED, DARK];
    }
    if (st?.run === RUN.HEAT && st.temp !== null && st.setpoint !== null
        && Math.abs(st.temp - st.setpoint) <= MANUAL_TOL_C) {
        return [YELLOW, DARK];
    }
    return [DARK, YELLOW];
}

/*
 * The right edge of the band: "4/12" while a program goes, nothing on the end screen and in the disk mode (the glass
 * has nothing there either), else the module in the socket.
 */
function bandRight(st) {
    if (st.run === RUN.PROG) {
        return st.steps !== 0 ? `${st.step}/${st.steps}` : '';
    }
    return st.run === RUN.END || st.run === RUN.DISK || st.module === 'NONE' ? '' : st.module;
}

/* One row of the column: a picture and the text right-aligned at the panel's edge, the pictures in one column. */
function columnRow(top, name, s, fill) {
    const out = [text(W - 10, top, s, ROW, fill, 'end')];

    if (name) {
        const size = iconSize(name, COL_PX);
        const x = W - 10 - textWidth('000W', ROW) - 8 - COL_W + (COL_W - size.w) / 2;

        out.push(icon(name, x, top + (capHeight(ROW) - size.h) / 2, COL_PX, fill));
    }
    return out;
}

/* Draws the header into svg from the link's state. */
export function drawStatus(svg, ls) {
    const st = ls.st;
    const linked = ls.linked && st !== null;
    const [bg, fg] = bandColours(linked ? st : null);
    const out = [rect(0, 0, W, STATUS_H, { fill: DARK }), rect(0, 0, W, BAND, { fill: bg })];

    /* the band */
    const right = linked ? bandRight(st) : '';
    const rightW = right ? textWidth(right, 22) + 14 : 0;
    /* TITLE carries the glass's right part after a space, as the plate's log line does (main.c put_bar()): it is
       drawn against the right edge here, so it is cut off the title. During a program any " N/M" goes: the plate
       redraws its title once a second, so for up to that long after a step changes TITLE still has the last one */
    const tail = !linked ? ''
        : st.run === RUN.PROG ? st.title.match(/ \d+\/\d+$/)?.[0] ?? ''
            : right && st.title.endsWith(` ${right}`) ? ` ${right}` : '';
    const title = !linked ? 'No link' : tail ? st.title.slice(0, -tail.length) : st.title;
    const titleSize = fitSize(title, 24, W - 20 - rightW);

    out.push(text(10, (BAND - capHeight(titleSize)) / 2, title, titleSize, fg));
    if (right) {
        out.push(text(W - 10, (BAND - capHeight(22)) / 2, right, 22, fg, 'end'));
    }
    /* the temperature */
    const temp = linked && st.temp !== null ? String(Math.round(st.temp)) : '---';
    const tempFill = linked && st.temp !== null && st.temp > HOT_C ? RED : CYAN;
    const tw = textWidth(temp, BIG);

    out.push(text(10, ROW_TOPS[0], temp, BIG, tempFill));
    if (linked && st.temp !== null) {
        out.push(icon('deg', 16 + tw, ROW_TOPS[0], 4, tempFill), text(36 + tw, ROW_TOPS[0], 'C', 30, tempFill));
    }
    /* the setpoint, the watts taken and the watts available */
    if (linked) {
        const source = st.input === 'DC' ? 'plug' : st.input === 'USB' || st.input === 'PD' ? 'usb' : null;

        out.push(...columnRow(ROW_TOPS[0], 'arrowR', st.setpoint !== null ? String(Math.round(st.setpoint)) : 'OFF', CYAN));
        out.push(...columnRow(ROW_TOPS[1], 'heat', `${Math.round(st.power)}W`, CYAN));
        out.push(...columnRow(ROW_TOPS[2], source, `${Math.round(st.available)}W`, GREY));
    }
    /* the message bar */
    const message = linked ? st.message : 'searching';
    const msgRight = linked ? st.right : '';
    const both = message + (msgRight ? `  ${msgRight}` : '');
    const size = fitSize(both, 19, W - 20);
    const top = STATUS_H - 11 - (capHeight(19) + capHeight(size)) / 2;

    out.push(text(10, top, message, size, CYAN));
    if (msgRight) {
        out.push(text(W - 10, top, msgRight, size, CYAN, 'end'));
    }
    svg.replaceChildren(...out);
}
