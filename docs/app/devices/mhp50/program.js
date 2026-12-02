/*
 * A program as the editor holds it: the list of its lines, each with an id that stays with the line through the edits
 * of the cards (gcode.js reads them). The text is what is stored and saved; the cards and the fields are a view of it.
 * A line is a command shown as a card (a ramp K203, a hold K107, a wait to cool K201, the fan M200, the LED M150, a
 * beep K150), a field of the program (the name P001, the tolerance P150, the settles P151 and P152), or a line kept as
 * it is written (a comment, a blank line, a command the editor has no card for). A card or a field that is edited
 * rewrites its own line from its template and keeps the line's "; comment"; nothing else in the text moves. A card is
 * found by its id, never by its order, so moving, inserting or deleting one cannot touch the other lines. No DOM.
 */

import { argOf, check, nameOfLine, tokenizeLine } from './gcode.js';

let nextId = 1;
const encoder = new TextEncoder();

/* The kind of a line's command: a card, a field, or null for a line kept as written. */
const KINDS = {
    K203: 'ramp', K107: 'hold', K201: 'wait', M200: 'fan', M150: 'led', K150: 'beep',
    P1: 'name', P150: 'tol', P151: 'settleRamp', P152: 'settleHold',
};
export const CARD_KINDS = Object.freeze(['ramp', 'hold', 'wait', 'fan', 'led', 'beep']);
export const FIELD_KINDS = Object.freeze(['name', 'tol', 'settleRamp', 'settleHold']);

export function kindOf(cmd) {
    return cmd === null ? null : KINDS[`${cmd.letter}${cmd.number}`] ?? null;
}

export const isCard = (kind) => CARD_KINDS.includes(kind);

/* A program out of the text of a file: its lines, and the line end the file uses, which a save keeps. */
export function createProgram(text) {
    return {
        eol: /\r\n/.test(text) ? '\r\n' : '\n',
        lines: text.split(/\r\n|\r|\n/).map((t) => ({ id: nextId++, text: t })),
    };
}

/* The text with LF between the lines, as the text view shows it. */
export function textOf(prog) {
    return prog.lines.map((l) => l.text).join('\n');
}

/* The bytes a save writes: the lines with the file's own line end. */
export function bytesOf(prog) {
    return encoder.encode(prog.lines.map((l) => l.text).join(prog.eol));
}

/*
 * The text view's text taken in. The lines that did not change at either end keep their ids; so do the lines between
 * when there are as many of them as before (a line edited in place).
 */
export function setText(prog, text) {
    const old = prog.lines;
    const next = text.split(/\r\n|\r|\n/);
    let a = 0;
    let b = 0;

    while (a < old.length && a < next.length && old[a].text === next[a]) {
        a++;
    }
    while (b < old.length - a && b < next.length - a && old[old.length - 1 - b].text === next[next.length - 1 - b]) {
        b++;
    }
    const oldMid = old.slice(a, old.length - b);
    const newMid = next.slice(a, next.length - b);

    prog.lines = [
        ...old.slice(0, a),
        ...newMid.map((t, i) => ({ id: oldMid.length === newMid.length ? oldMid[i].id : nextId++, text: t })),
        ...old.slice(old.length - b),
    ];
}

const indexOf = (prog, id) => prog.lines.findIndex((l) => l.id === id);

/*
 * The line rewritten with code as its command: its indent and its comment kept, the comment at the column it stood
 * at when the code still fits before it.
 */
export function rewrite(text, code) {
    const lead = /^[ \t]*/.exec(text)[0];
    const at = text.indexOf(';');
    const head = lead + code;

    if (at < 0) {
        return head;
    }
    return head.length < at ? head.padEnd(at) + text.slice(at) : `${head} ${text.slice(at)}`;
}

/* The comment of a line, without its ';' and the blanks around it; '' when it has none. */
export function commentOf(text) {
    const at = text.indexOf(';');

    return at < 0 ? '' : text.slice(at + 1).trim();
}

/* The line of id rewritten with code as its command. */
export function setCode(prog, id, code) {
    const line = prog.lines[indexOf(prog, id)];

    if (line) {
        line.text = rewrite(line.text, code);
    }
}

/* Where a line goes that is put at the end: before the empty line after the last line end, if there is one. */
function endIndex(prog) {
    const n = prog.lines.length;

    return n > 1 && prog.lines[n - 1].text === '' ? n - 1 : n;
}

/* A new line of text after the line of id (null: at the end); returns its id. */
export function insertAfter(prog, id, text) {
    const at = id === null ? endIndex(prog) : indexOf(prog, id) + 1;
    const line = { id: nextId++, text };

    prog.lines.splice(at, 0, line);
    return line.id;
}

export function removeLine(prog, id) {
    const at = indexOf(prog, id);

    if (at >= 0) {
        prog.lines.splice(at, 1);
    }
}

/* The card of id trades places with the card before it (dir -1) or after it (+1); the other lines stay where they are. */
export function moveCard(prog, id, dir) {
    const at = indexOf(prog, id);

    for (let i = at + dir; i >= 0 && i < prog.lines.length; i += dir) {
        if (isCard(kindOf(tokenizeLine(prog.lines[i].text)))) {
            [prog.lines[at], prog.lines[i]] = [prog.lines[i], prog.lines[at]];
            return true;
        }
    }
    return false;
}

/* ---- numbers ------------------------------------------------------------------------------------------------------ */

/* A value x1000 as text: 150000 is "150", 1500 "1.5". */
export function milliText(m) {
    return m === null ? '' : String(m / 1000);
}

/* A number as a G-code argument, to the thousandth the plate reads. */
export function numberText(v) {
    return String(Math.round(v * 1000) / 1000);
}

/* A number typed into a card: a comma taken for a point; null when it is not a number. */
export function typedNumber(s) {
    const t = String(s).trim().replace(',', '.');

    return /^[+-]?(\d+\.?\d*|\.\d+)$/.test(t) ? Number(t) : null;
}

/* What a card writes for a typed value: the number as typed (a comma made a point), or the text itself. */
function typed(s) {
    return String(s).trim().replace(',', '.');
}

/* ---- the cards ---------------------------------------------------------------------------------------------------- */

/* The time units a ramp and a hold are written in: the letter, the seconds of one, the card's word. */
export const TIME_UNITS = Object.freeze([
    { letter: 'C', seconds: 1, word: 's' },
    { letter: 'M', seconds: 60, word: 'min' },
    { letter: 'H', seconds: 3600, word: 'h' },
]);

/* The units a ramp's rate is shown in; R is written per hour. */
export const RATE_UNITS = Object.freeze([
    { per: 3600, word: '°C/s' },
    { per: 60, word: '°C/min' },
    { per: 1, word: '°C/h' },
]);

/* x is a whole number of thousandths (to a millionth of one). */
const exactMilli = (x) => Math.abs(x * 1000 - Math.round(x * 1000)) < 1e-6;

/*
 * The time of a line's H, M and C arguments: { unit (an entry of TIME_UNITS), value (text) }. The unit is the one the
 * line is written in; a line written in several shows the total in the largest unit that holds it exactly and at
 * least once (M1 C30 as 1.5 min, not 0.025 h).
 */
function timeOf(cmd) {
    const parts = TIME_UNITS.map((u) => ({ u, m: argOf(cmd, u.letter) })).filter((p) => p.m !== null);

    if (parts.length === 0) {
        return { unit: TIME_UNITS[0], value: '' };
    }
    if (parts.length === 1) {
        return { unit: parts[0].u, value: milliText(parts[0].m) };
    }
    const seconds = parts.reduce((s, p) => s + p.m * p.u.seconds, 0) / 1000;
    const unit = [...TIME_UNITS].reverse().find((u) => seconds / u.seconds >= 1 && exactMilli(seconds / u.seconds))
        ?? TIME_UNITS[0];

    return { unit, value: numberText(seconds / unit.seconds) };
}

/* The rate unit a rate (C per hour) reads best in: the largest that shows it in hundredths. */
export function rateUnitFor(perHour) {
    return RATE_UNITS.find((u) => Math.abs((perHour / u.per) * 100 - Math.round((perHour / u.per) * 100)) < 1e-6)
        ?? RATE_UNITS[2];
}

/*
 * What a card shows of a line: its kind and the values of its fields as text, the arguments as the line has them
 * (the last of a letter given twice, as the plate takes it).
 */
export function cardOf(text) {
    const cmd = tokenizeLine(text);
    const kind = kindOf(cmd);
    const s = milliText(cmd && argOf(cmd, 'S'));

    switch (kind) {
    case 'ramp': {
        const r = argOf(cmd, 'R');

        return {
            kind, s, mode: r === null ? 'time' : r === 0 ? 'once' : 'rate', ...timeOf(cmd),
            rate: r === null || r === 0 ? null : r / 1000,
        };
    }
    case 'hold':
        return { kind, s, ...timeOf(cmd) };
    case 'wait':
    case 'fan':
        return { kind, s };
    case 'led':
        return { kind, r: milliText(argOf(cmd, 'R') ?? 0), g: milliText(argOf(cmd, 'G') ?? 0), b: milliText(argOf(cmd, 'B') ?? 0) };
    case 'beep':
        return { kind };
    default:
        return null;
    }
}

/* name<value> when value holds something; empty fields write no argument, and the plate says what is missing. */
const arg = (letter, value) => (typed(value) === '' ? '' : ` ${letter}${typed(value)}`);

/*
 * The command a card writes: c holds its fields as typed (s, mode, value and unit for a time, rate as typed with
 * rateUnit for a rate, r g b for the LED).
 */
export function codeOf(c) {
    switch (c.kind) {
    case 'ramp': {
        if (c.mode === 'once') {
            return `K203${arg('S', c.s)} R0`;
        }
        if (c.mode === 'rate') {
            const v = typedNumber(c.rate);

            return `K203${arg('S', c.s)}${arg('R', v === null ? c.rate : numberText(v * c.rateUnit.per))}`;
        }
        return `K203${arg('S', c.s)}${arg(c.unit.letter, c.value)}`;
    }
    case 'hold':
        return `K107${arg('S', c.s)}${arg(c.unit.letter, c.value)}`;
    case 'wait':
        return `K201${arg('S', c.s)}`;
    case 'fan':
        return `M200${arg('S', c.s)}`;
    case 'led':
        return `M150${arg('R', c.r)}${arg('G', c.g)}${arg('B', c.b)}`;
    default:
        return 'K150';
    }
}

/*
 * The line a new card of kind starts as, after a step that leaves the setpoint at to (C; null when nothing sets it
 * yet), within maxC.
 */
export function newCard(kind, to, maxC) {
    const base = to ?? 25;

    switch (kind) {
    case 'ramp': {
        let s = Math.min(maxC, Math.round((base + 50) / 5) * 5);

        if (s === base) {
            s = base - 50;
        }
        return `K203 S${s} C60`;
    }
    case 'hold':
        return `K107 S${to === null || to < 50 ? 150 : to} C60`;
    case 'wait':
        return 'K201 S60';
    case 'fan':
        return 'M200 S100';
    case 'led':
        return 'M150 R255 G80 B0';
    default:
        return 'K150';
    }
}

/* ---- the fields --------------------------------------------------------------------------------------------------- */

/* The order the fields go in at the top of a program, and their commands. */
const FIELD_CMD = { name: 'P001', tol: 'P150', settleRamp: 'P151', settleHold: 'P152' };

/* The lines of a field, in their order: the plate takes the last. */
function fieldLines(prog, key) {
    return prog.lines.filter((l) => kindOf(tokenizeLine(l.text)) === key);
}

/*
 * What the fields of the program say, as text: name (the whole of it; the plate keeps 31 bytes, kept), tol and its unit
 * ('C' or '%'), settleRamp and settleHold in seconds; '' where the program has no line for it (the plate's default).
 */
export function fieldsOf(prog) {
    const last = (key) => fieldLines(prog, key).at(-1)?.text ?? null;
    const name = last('name');
    const tolCmd = last('tol') === null ? null : tokenizeLine(last('tol'));
    const pct = tolCmd !== null && argOf(tolCmd, 'P') !== null && argOf(tolCmd, 'D') === null;
    const settle = (key) => (last(key) === null ? '' : milliText(argOf(tokenizeLine(last(key)), 'C')));
    const n = name === null ? { kept: '', full: '' } : nameOfLine(name);

    return {
        name: n.full, nameKept: n.kept,
        tol: tolCmd === null ? '' : milliText(argOf(tolCmd, pct ? 'P' : 'D')), tolUnit: pct ? '%' : 'C',
        settleRamp: settle('settleRamp'), settleHold: settle('settleHold'),
    };
}

/* Where a new line of field key goes: among the other fields in their order, else before the first command. */
function fieldIndex(prog, key) {
    const order = FIELD_KINDS.indexOf(key);
    const kinds = prog.lines.map((l) => {
        const cmd = tokenizeLine(l.text);

        return { cmd, kind: kindOf(cmd) };
    });
    let after = -1;
    let before = -1;

    kinds.forEach((k, i) => {
        const o = FIELD_KINDS.indexOf(k.kind);

        if (o >= 0 && o < order) {
            after = i;
        } else if (o > order && before < 0) {
            before = i;
        }
    });
    if (after >= 0) {
        return after + 1;
    }
    if (before >= 0) {
        return before;
    }
    const first = kinds.findIndex((k) => k.cmd !== null);

    return first >= 0 ? first : endIndex(prog);
}

/*
 * Field key set to value (text; unit 'C' or '%' for the tolerance): the last line of it rewritten, or a new line where
 * the fields go. An emptied field is one being typed in anew (on a phone a number is changed by wiping it first): its
 * line stays, comment and all, as the bare command, and dropField() takes it away if the field is left empty.
 */
export function setField(prog, key, value, unit = 'C') {
    /* a ';' in a name would begin the line's comment, and every next letter would carry the old comment over again */
    const v = key === 'name' ? value.split(';')[0].trim() : typed(value);
    const lines = fieldLines(prog, key);

    if (v === '') {
        if (lines.length !== 0) {
            lines.at(-1).text = rewrite(lines.at(-1).text, FIELD_CMD[key]);
        }
        return;
    }
    const code = key === 'name' ? `P001 ${v}`
        : key === 'tol' ? `P150 ${unit === '%' ? 'P' : 'D'}${v}` : `${FIELD_CMD[key]} C${v}`;

    if (lines.length !== 0) {
        lines.at(-1).text = rewrite(lines.at(-1).text, code);
    } else {
        prog.lines.splice(fieldIndex(prog, key), 0, { id: nextId++, text: code });
    }
}

/* A field left empty: every line of it taken away, so the plate's default holds. */
export function dropField(prog, key) {
    const lines = fieldLines(prog, key);

    prog.lines = prog.lines.filter((l) => !lines.includes(l));
}

/* ---- what the editor shows ---------------------------------------------------------------------------------------- */

/*
 * The program checked as the plate checks it (gcode.js check(), with the plate at startDc and the module's highest
 * setpoint maxDc) and each line with what the editor needs of it: { line (from 1), id, text, kind, problems (the
 * reasons of the plate and of the plan on that line), from and to (the setpoint, 0.1 C, before and after the line;
 * null before anything sets one), ms (its planned time) }.
 */
export function analyse(prog, startDc, maxDc) {
    const bytes = bytesOf(prog);
    const result = check(bytes, { startDc, maxDc });
    const byLine = new Map();
    let cur = startDc;
    let set = false;

    for (const p of result.problems) {
        byLine.set(p.line, [...(byLine.get(p.line) ?? []), p]);
    }
    const lines = prog.lines.map((l, i) => {
        const line = i + 1;
        const kind = kindOf(result.parsed.lines[i]?.cmd ?? null);
        const from = result.plan.lineFrom.get(line) ?? cur;
        const entry = {
            line, id: l.id, text: l.text, kind, problems: byLine.get(line) ?? [],
            from: set || result.plan.lineFrom.has(line) ? from : null, ms: result.plan.lineMs.get(line) ?? 0,
        };

        if (result.plan.lineTo.has(line)) {
            cur = result.plan.lineTo.get(line);
            set = true;
        }
        entry.to = set ? cur : null;
        return entry;
    });
    return { ...result, lines, bytes: bytes.length };
}
