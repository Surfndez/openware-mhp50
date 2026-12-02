/*
 * The G-code the plate runs, a mirror of the firmware: the tokenizer and the checks of fw/app/profile.c
 * profile_parse(), the planned length of a step of profile_step_ms(), the plan of a run of fw/app/chart.c
 * chart_plan_of() and plan_at(), and the words fw/app/main.c program_block() gives for a program that will not start.
 * It changes together with those files: what the plate accepts this accepts, what it rejects this rejects on the same
 * line and for the same reason, in the words of the plate's log ("K203 needs S"). The format is in fw/app/profile.h.
 *
 * It works on the bytes of the file, as the plate does (UTF-8: a no-break space separates, a name is cut at 31 bytes),
 * with the numbers the plate uses: temperatures in tenths of a degree, times in milliseconds, numbers read as integers
 * times 1000. No DOM: node runs it as well (the parity check against the firmware built for this computer).
 */

export const MAX_TEXT = 4096;           /* PROFILE_MAX_TEXT: bytes in a file */
export const MAX_STEPS = 32;            /* PROFILE_MAX_STEPS */
const NAME_LEN = 32;                    /* PROFILE_NAME_LEN, with the terminating zero */

const MAX_ARGS = 5;
const MAX_NUMBER = 2000000000;          /* x1000: a larger value saturates */
const MAX_TEMP_MILLI = 3276700;         /* the largest temperature a 0.1 C int16 holds */
const TOL_DEFAULT_DC = 20;              /* no P150: 2.0 C */
const TOL_MAX_MILLI = 400000;           /* P150 D: 400.0 C */
const TOL_PCT_MAX_MILLI = 100000;       /* P150 P: 100 % */
const SETTLE_RAMP_MS = 5000;            /* no P151 */
const SETTLE_HOLD_MS = 20000;           /* no P152 */
const SETTLE_MAX_MS = 3600000;          /* P151 and P152 take 0 to 3600 s */
const UINT32_MAX = 4294967295;

/* The setpoints a run takes (fw/app/main.c MIN_DC, PLATE_MAX_DC, ADAPTER_MAX_DC), 0.1 C. */
export const MIN_DC = 500;
export const PLATE_MAX_DC = 3500;
export const ADAPTER_MAX_DC = 4000;

/* enum profile_step_kind */
export const KIND = Object.freeze({
    RAMP_RATE: 0,                       /* arg: rate, 0.001 C/h */
    RAMP_TIME: 1,                       /* arg: duration, ms */
    JUMP: 2,
    HOLD: 3,                            /* arg: duration, ms */
    WAIT: 4,                            /* target: the temperature to wait for */
    FAN: 5,                             /* arg: percent */
    BEEP: 6,
    LED: 7,                             /* arg: R << 16 | G << 8 | B */
});

/* A step carries a target the limits check and the next step plans from: all but fan, beep and LED. */
export function hasTarget(kind) {
    return kind <= KIND.WAIT;
}

/* A step brings the setpoint to its target: ramps, jumps and holds. */
function setsSetpoint(kind) {
    return kind <= KIND.HOLD;
}

/* ---- the tokenizer (profile.c tokenize()) ------------------------------------------------------------------------- */

const isAlpha = (b) => (b >= 0x61 && b <= 0x7A) || (b >= 0x41 && b <= 0x5A);
const isDigit = (b) => b >= 0x30 && b <= 0x39;
const isSpace = (b) => b === 0x20 || (b >= 0x09 && b <= 0x0D);
const upper = (b) => (b >= 0x61 && b <= 0x7A ? b - 0x20 : b);
const SEMI = 0x3B;

/*
 * The length in bytes of the separator at p, or 0: the ASCII spaces and every Unicode character drawn as a space,
 * the zero-width ones and the byte-order mark included; the degree sign, which shares the no-break space's lead byte,
 * is not one.
 */
function separatorLen(buf, p, end) {
    const at = (i) => (p + i < end ? buf[p + i] : 0);
    const b0 = at(0);
    const b1 = at(1);
    const b2 = at(2);

    if (p >= end) {
        return 0;
    }
    if (b0 < 0x80) {
        return isSpace(b0) ? 1 : 0;
    }
    if (b0 === 0xC2 && b1 === 0xA0) {
        return 2;
    }
    if (b0 === 0xE1 && b1 === 0x9A && b2 === 0x80) {
        return 3;
    }
    if (b0 === 0xE2 && b1 === 0x80) {
        return (b2 >= 0x80 && b2 <= 0x8B) || b2 === 0xAF ? 3 : 0;
    }
    if (b0 === 0xE2 && b1 === 0x81 && b2 === 0x9F) {
        return 3;
    }
    if (b0 === 0xE3 && b1 === 0x80 && b2 === 0x80) {
        return 3;
    }
    if (b0 === 0xEF && b1 === 0xBB && b2 === 0xBF) {
        return 3;
    }
    return 0;
}

function skipSeparators(buf, p, end) {
    let n;

    while ((n = separatorLen(buf, p, end)) !== 0) {
        p += n;
    }
    return p;
}

/* The end of the token at p: the next separator, ';' or the end of the line. */
function tokenEnd(buf, p, end) {
    while (p < end && separatorLen(buf, p, end) === 0 && buf[p] !== SEMI) {
        p++;
    }
    return p;
}

/* [sign] digits [. digits] at p into x1000; a nonzero value never rounds down to 0. */
function parseNumber(buf, p, end) {
    let neg = false;
    let nonzero = false;
    let hasDigit = false;
    let whole = 0;
    let frac = 0;
    let scale = 100;

    if (p < end && (buf[p] === 0x2B || buf[p] === 0x2D)) {
        neg = buf[p] === 0x2D;
        p++;
    }
    while (p < end && isDigit(buf[p])) {
        whole = whole * 10 + (buf[p] - 0x30);
        if (whole > MAX_NUMBER / 1000) {
            whole = MAX_NUMBER / 1000;
        }
        nonzero ||= buf[p] !== 0x30;
        hasDigit = true;
        p++;
    }
    if (p < end && buf[p] === 0x2E) {
        p++;
        while (p < end && isDigit(buf[p])) {
            if (scale !== 0) {
                frac += scale * (buf[p] - 0x30);
                scale = Math.trunc(scale / 10);
            }
            nonzero ||= buf[p] !== 0x30;
            hasDigit = true;
            p++;
        }
    }
    let v = whole * 1000 + frac;

    if (v === 0 && nonzero) {
        v = 1;
    }
    return { p, milli: neg ? -v : v, hasDigit };
}

/*
 * One line, buf[p..end): its command letter (upper case) and number, the <letter><number> arguments up to ';' and
 * what went wrong in them; null for a line that holds no command (blank, comment, prose). rest is where the text
 * after the command number begins.
 */
function tokenize(buf, p, end) {
    p = skipSeparators(buf, p, end);
    if (p >= end || !isAlpha(buf[p])) {
        return null;
    }
    const c = {
        letter: String.fromCharCode(upper(buf[p++])), number: 0, rest: 0, end, args: [],
        overflow: false, malformed: false, split: false,
    };

    if (p >= end || !isDigit(buf[p])) {
        return null;
    }
    while (p < end && isDigit(buf[p])) {
        if (c.number < 100000) {
            c.number = c.number * 10 + (buf[p] - 0x30);
        }
        p++;
    }
    c.rest = p;
    while (p < end && buf[p] !== SEMI) {
        p = skipSeparators(buf, p, end);
        if (p >= end || buf[p] === SEMI) {
            break;
        }
        if (!isAlpha(buf[p])) {
            /* a bare number spoils the line, digit-free junk does not */
            let digit = false;

            while (p < end && separatorLen(buf, p, end) === 0 && buf[p] !== SEMI) {
                digit ||= isDigit(buf[p]);
                p++;
            }
            if (digit) {
                c.malformed = true;
            }
            continue;
        }
        const letter = String.fromCharCode(upper(buf[p++]));
        const num = parseNumber(buf, p, end);

        if (!num.hasDigit) {
            /* a word of several letters is prose; a lone letter is an argument whose value was eaten */
            p = tokenEnd(buf, num.p, end);
            if (p === num.p) {
                c.malformed = true;
            }
            continue;
        }
        p = num.p;
        /* a run of separators with a UTF-8 one in it that ends on the rest of this number cut it in two */
        {
            let scan = p;
            let utf8 = false;
            let n;

            while ((n = separatorLen(buf, scan, end)) !== 0) {
                utf8 ||= n > 1;
                scan += n;
            }
            if (utf8 && scan < end && (isDigit(buf[scan])
                || ((buf[scan] === 0x2E || buf[scan] === 0x2C) && scan + 1 < end && isDigit(buf[scan + 1])))) {
                c.split = true;
            }
        }
        /* the number must be followed by a separator, ';' or the end */
        if (p < end && separatorLen(buf, p, end) === 0 && buf[p] !== SEMI) {
            c.malformed = true;
            p = tokenEnd(buf, p, end);
            continue;
        }
        if (c.args.length < MAX_ARGS) {
            c.args.push({ letter, milli: num.milli });
        } else {
            c.overflow = true;
        }
    }
    return c;
}

/* How many arguments carry the letter, and the value of the last one (0 when none). */
function argGet(c, letter) {
    let n = 0;
    let v = 0;

    for (const a of c.args) {
        if (a.letter === letter) {
            v = a.milli;
            n++;
        }
    }
    return { n, v };
}

/* Every argument letter is one of the letters. */
function argsOnly(c, letters) {
    return c.args.every((a) => letters.includes(a.letter));
}

/* x1000 to 0.1, to the nearest (an int32 division). */
function milliToDc(milli) {
    return Math.trunc((milli + 50) / 100);
}

/* H hours, M minutes and C seconds (each x1000) in ms. */
function hmcToMs(h, m, sec) {
    return h * 3600 + m * 60 + sec;
}

/* ---- the checks (profile.c convert_*()) ---------------------------------------------------------------------------- */

function addStep(p, kind, line, target, arg) {
    if (p.steps.length >= MAX_STEPS) {
        return 'too many steps';
    }
    p.steps.push({ kind, line, target, arg });
    return null;
}

/* The step the next one starts from, null when that is not known yet: nothing before it, or a wait. */
function lastTempStep(p) {
    for (let i = p.steps.length; i > 0; i--) {
        if (setsSetpoint(p.steps[i - 1].kind)) {
            return p.steps[i - 1];
        }
        if (p.steps[i - 1].kind === KIND.WAIT) {
            return null;
        }
    }
    return null;
}

function convertK203(c, p, line) {
    const s = argGet(c, 'S');
    const r = argGet(c, 'R');
    const h = argGet(c, 'H');
    const m = argGet(c, 'M');
    const sec = argGet(c, 'C');

    if (!argsOnly(c, 'SRHMC')) {
        return 'K203 takes only S, R, H, M and C';
    }
    if (c.malformed) {
        return 'malformed number';
    }
    if (s.n > 1 || r.n > 1 || h.n > 1 || m.n > 1 || sec.n > 1) {
        return 'repeated argument';
    }
    if (s.n === 0) {
        return 'K203 needs S';
    }
    if (s.v <= 0) {
        return 'target must be above 0';
    }
    if (s.v > MAX_TEMP_MILLI) {
        return 'target too high';
    }
    if (h.v < 0 || m.v < 0 || sec.v < 0) {
        return 'negative duration';
    }
    const target = milliToDc(s.v);

    if (r.n) {
        if (r.v < 0) {
            return 'negative rate';
        }
        if (r.v > 0) {
            return addStep(p, KIND.RAMP_RATE, line, target, r.v);
        }
        if (h.n || m.n || sec.n) {
            return 'R0 with H, M or C';
        }
        return addStep(p, KIND.JUMP, line, target, 0);
    }
    if (h.n || m.n || sec.n) {
        const ms = hmcToMs(h.v, m.v, sec.v);

        if (ms === 0) {
            return 'zero duration';
        }
        if (ms > UINT32_MAX) {
            return 'duration too long';
        }
        const prev = lastTempStep(p);

        if (prev !== null && prev.target === target) {
            return 'H, M or C without a temperature change';
        }
        return addStep(p, KIND.RAMP_TIME, line, target, ms);
    }
    return 'K203 needs R, H, M or C';
}

function convertK107(c, p, line) {
    if (c.malformed) {
        return 'malformed number';
    }
    if (!argsOnly(c, 'SHMCA')) {
        return 'K107 takes only S, H, M, C and A';
    }
    const s = argGet(c, 'S');
    const h = argGet(c, 'H');
    const m = argGet(c, 'M');
    const sec = argGet(c, 'C');
    const a = argGet(c, 'A');

    if (s.n > 1 || h.n > 1 || m.n > 1 || sec.n > 1 || a.n > 1) {
        return 'repeated argument';
    }
    if (a.n && a.v !== 0) {
        return 'only A0 is supported';
    }
    if (s.n === 0) {
        return 'K107 needs S';
    }
    if (s.v <= 0) {
        return 'target must be above 0';
    }
    if (s.v > MAX_TEMP_MILLI) {
        return 'target too high';
    }
    if (h.v < 0 || m.v < 0 || sec.v < 0) {
        return 'negative duration';
    }
    const ms = hmcToMs(h.v, m.v, sec.v);

    if (ms > UINT32_MAX) {
        return 'duration too long';
    }
    const target = milliToDc(s.v);
    let err = addStep(p, KIND.JUMP, line, target, 0);

    if (err === null && ms > 0) {
        err = addStep(p, KIND.HOLD, line, target, ms);
    }
    return err;
}

function convertK201(c, p, line) {
    if (c.malformed) {
        return 'malformed number';
    }
    if (!argsOnly(c, 'S')) {
        return 'K201 takes only S';
    }
    const s = argGet(c, 'S');

    if (s.n !== 1) {
        return 'K201 needs one S';
    }
    if (s.v <= 0) {
        return 'temperature must be above 0';
    }
    if (s.v > MAX_TEMP_MILLI) {
        return 'temperature too high';
    }
    return addStep(p, KIND.WAIT, line, milliToDc(s.v), 0);
}

function convertM200(c, p, line) {
    if (c.malformed) {
        return 'malformed number';
    }
    if (!argsOnly(c, 'S')) {
        return 'M200 takes only S';
    }
    const s = argGet(c, 'S');

    if (s.n !== 1) {
        return 'M200 needs one S';
    }
    if (s.v < 0 || s.v > 100000 || s.v % 1000 !== 0) {
        return 'fan speed must be a whole number of percent, 0 to 100';
    }
    return addStep(p, KIND.FAN, line, 0, s.v / 1000);
}

function convertM150(c, p, line) {
    const v = [0, 0, 0];

    if (c.malformed) {
        return 'malformed number';
    }
    if (!argsOnly(c, 'RGB')) {
        return 'M150 takes only R, G and B';
    }
    for (let i = 0; i < 3; i++) {
        const a = argGet(c, 'RGB'[i]);

        if (a.n) {
            v[i] = a.v;
        }
        if (a.n > 1) {
            return 'repeated argument';
        }
        if (v[i] < 0 || v[i] > 255000 || v[i] % 1000 !== 0) {
            return 'colour must be a whole number from 0 to 255';
        }
    }
    return addStep(p, KIND.LED, line, 0, ((v[0] / 1000) << 16) | ((v[1] / 1000) << 8) | (v[2] / 1000));
}

function convertK150(c, p, line) {
    if (c.args.length !== 0 || c.malformed || c.overflow) {
        return 'K150 takes no numbers';
    }
    return addStep(p, KIND.BEEP, line, 0, 0);
}

/* P001: the rest of the line up to ';', the blanks around it taken off, cut at 31 bytes without cutting a character. */
function nameOf(buf, c) {
    const start = skipSeparators(buf, c.rest, c.end);
    let stop = start;

    for (let q = start; q < c.end && buf[q] !== SEMI; q++) {
        if (!isSpace(buf[q])) {
            stop = q + 1;
        }
    }
    let n = stop - start;

    if (n > NAME_LEN - 1) {
        n = NAME_LEN - 1;
        while (n > 0 && (buf[start + n] & 0xC0) === 0x80) {
            n--;
        }
    }
    return { empty: stop === start, bytes: buf.subarray(start, start + n), full: buf.subarray(start, stop) };
}

const decoder = new TextDecoder();

function convertP001(buf, c, p) {
    const name = nameOf(buf, c);

    if (name.empty) {
        return 'P001 needs a name';
    }
    p.name = decoder.decode(name.bytes);
    return null;
}

function convertP106(c, p) {
    const s = argGet(c, 'S');

    if (c.split) {
        return 'number cut by a space';
    }
    if (s.n !== 1) {
        return 'P106 needs one S';
    }
    if (s.v <= 0) {
        return 'limit must be above 0';
    }
    if (s.v % 1000 !== 0) {
        return 'limit must be a whole number';
    }
    if (s.v > MAX_TEMP_MILLI) {
        return 'limit too high';
    }
    p.p106 = milliToDc(s.v);
    return null;
}

function convertP150(c, p) {
    const d = argGet(c, 'D');
    const pct = argGet(c, 'P');

    if (c.split) {
        return 'number cut by a space';
    }
    if (!argsOnly(c, 'DP')) {
        return 'P150 takes only D or P';
    }
    if (d.n > 1 || pct.n > 1) {
        return 'repeated argument';
    }
    if (d.n + pct.n !== 1) {
        return 'P150 needs D or P';
    }
    const v = d.n ? d.v : pct.v;

    if (v < 0) {
        return 'tolerance below 0';
    }
    if (pct.n && v > TOL_PCT_MAX_MILLI) {
        return 'tolerance above 100 %';
    }
    if (d.n && v > TOL_MAX_MILLI) {
        return 'tolerance above 400.0 C';
    }
    p.tol = milliToDc(v);
    p.tolPct = pct.n !== 0;
    return null;
}

/* P151 and P152, the settle of a ramp step and the one before a hold counts. */
function convertSettle(c, p, which) {
    const sec = argGet(c, 'C');
    const cmd = which === 'settleRamp' ? 'P151' : 'P152';

    if (c.split) {
        return 'number cut by a space';
    }
    if (!argsOnly(c, 'C')) {
        return `${cmd} takes only C`;
    }
    if (sec.n !== 1) {
        return `${cmd} needs one C`;
    }
    if (sec.v < 0 || sec.v > SETTLE_MAX_MS) {
        return 'settle outside 0 to 3600 s';
    }
    p[which] = sec.v;                   /* x1000 of a second is already ms */
    return null;
}

/* The commands with numbers to check: too many arguments rejects them. */
function numeric(c) {
    return (c.letter === 'K' && [203, 107, 201].includes(c.number))
        || (c.letter === 'P' && [106, 150, 151, 152].includes(c.number))
        || (c.letter === 'M' && [200, 150].includes(c.number));
}

/* A command line: null when it is good or the plate does not run it, else the reason to reject the file. */
function convert(buf, c, p, line) {
    const is = (letter, number) => c.letter === letter && c.number === number;

    if (numeric(c) && c.overflow) {
        return 'too many arguments';
    }
    if (is('K', 203)) {
        return convertK203(c, p, line);
    }
    if (is('K', 107)) {
        return convertK107(c, p, line);
    }
    if (is('K', 201)) {
        return convertK201(c, p, line);
    }
    if (is('K', 150)) {
        return convertK150(c, p, line);
    }
    if (is('M', 200)) {
        return convertM200(c, p, line);
    }
    if (is('M', 150)) {
        return convertM150(c, p, line);
    }
    if (is('P', 1)) {
        return convertP001(buf, c, p);
    }
    if (is('P', 106)) {
        return convertP106(c, p);
    }
    if (is('P', 150)) {
        return convertP150(c, p);
    }
    if (is('P', 151)) {
        return convertSettle(c, p, 'settleRamp');
    }
    if (is('P', 152)) {
        return convertSettle(c, p, 'settleHold');
    }
    return null;
}

/* ---- the file (profile_parse()) ------------------------------------------------------------------------------------ */

const encoder = new TextEncoder();

/* The bytes of a text or of bytes. */
function bytesOf(input) {
    return typeof input === 'string' ? encoder.encode(input) : input;
}

/*
 * The program in input (a string, taken as UTF-8, or bytes) as the plate reads it:
 *   ok          profile_parse() accepts it
 *   errLine     the line it rejects it on, from 1; 0 when the whole file is to blame (longer than 4096 bytes); 0 when ok
 *   reason      why, in the plate's log words; '' when ok
 *   profile     { name, p106 (0.1 C, 0 none), tol (0.1 C or 0.1 %), tolPct, settleRamp, settleHold (ms),
 *               steps: [{ kind, line, target (0.1 C), arg }] }
 *   lines       one entry a line, from line 1: { cmd, error }: cmd the command the line holds as the tokenizer reads
 *               it ({ letter, number, args: [{ letter, milli }], malformed, overflow, split }), null for a line with
 *               none; error the reason the line is rejected, null when it is not
 *   problems    [{ line, reason }]: the first is the plate's; with collect the lines after it are checked as well, as
 *               if the bad lines were not there, which is the editor's guess at what is wrong further down
 *   bytes       the length of the file
 * collect: go on past the first bad line (the plate stops there).
 */
export function parse(input, { collect = false } = {}) {
    const buf = bytesOf(input);
    const end = buf.length;
    const profile = {
        name: '', p106: 0, tol: TOL_DEFAULT_DC, tolPct: false, settleRamp: SETTLE_RAMP_MS, settleHold: SETTLE_HOLD_MS,
        steps: [],
    };
    const out = { ok: false, errLine: 0, reason: '', profile, lines: [], problems: [], bytes: end };
    const reject = (line, reason) => {
        out.problems.push({ line, reason });
        if (out.problems.length === 1) {
            out.errLine = line;
            out.reason = reason;
        }
    };

    if (end > MAX_TEXT) {
        reject(0, `file longer than ${MAX_TEXT} bytes`);
        if (!collect) {
            return out;
        }
    }
    let cur = 0;
    let line = 0;

    while (cur < end) {
        let eol = cur;

        line++;
        while (eol < end && buf[eol] !== 0x0A && buf[eol] !== 0x0D) {
            eol++;
        }
        const c = tokenize(buf, cur, eol);
        const entry = { cmd: c, error: null };

        out.lines.push(entry);
        if (c !== null) {
            const before = profile.steps.length;
            const err = convert(buf, c, profile, line);

            if (err !== null) {
                entry.error = err;
                profile.steps.length = before;
                reject(line, err);
                if (!collect) {
                    return out;
                }
            }
        }
        if (eol < end) {
            if (buf[eol] === 0x0D && eol + 1 < end && buf[eol + 1] === 0x0A) {
                eol++;
            }
            eol++;
        }
        cur = eol;
    }
    if (profile.steps.length === 0) {
        reject(line, 'no steps');
    }
    out.ok = out.problems.length === 0;
    return out;
}

/* ---- the plan (profile_step_ms(), chart_plan_of(), plan_at()) ----------------------------------------------------- */

/* a / b rounded down, exact for the integers below 2^53 the plan deals in (a double division may round up). */
function divFloor(a, b) {
    const q = Math.floor(a / b);

    return q * b > a ? q - 1 : q;
}

/* The planned length of a step in ms when it begins with the setpoint at fromDc. */
export function stepMs(s, fromDc) {
    switch (s.kind) {
    case KIND.RAMP_RATE:
        return divFloor(Math.abs(s.target - fromDc) * 100 * 3600000, s.arg);
    case KIND.RAMP_TIME:
    case KIND.HOLD:
        return s.arg;
    default:
        return 0;
    }
}

/* The highest setpoint of the module in the socket: 400 C for an iron adapter, else 350 C (main.c max_dc()). */
export function maxDcOf(module) {
    return /^SA\d/.test(module ?? '') ? ADAPTER_MAX_DC : PLATE_MAX_DC;
}

/*
 * What the steps of the profile plan when the run starts with the plate at startDc, as chart_plan_of() works it out,
 * and the line of the plan as plan_at() draws it:
 *   totalMs       the sum of the planned times (each clamped to 2^32 - 1 ms, the sum too)
 *   peak          the highest target, 0.1 C; 0 when no step has one
 *   rows          the lines with a step on them, as the steps screen and the title's "4/5" count them
 *   tooHotLine    the first line with a target above min(maxDc, P106), or a setpoint below minDc; 0 when none
 *   tooLongLine   the first line whose step plans longer than 2^32 - 1 ms; 0 when none
 *   tooHot        every such line, [{ line, target }]; tooLong likewise, [{ line }]
 *   points        the plan: [{ t (ms from the start), v (0.1 C), wait }], a ramp a straight line, a jump and the step
 *                 after a K201 an upright one (wait set on the point after the drop of a K201)
 *   lineFrom      line -> the setpoint the first step of that line starts from, 0.1 C
 *   lineTo        line -> the setpoint after the line, 0.1 C
 *   lineMs        line -> the planned time of the steps of the line, ms
 */
export function planOf(profile, startDc, minDc = MIN_DC, maxDc = PLATE_MAX_DC) {
    let from = startDc;
    let hi = maxDc;
    let total = 0;
    const out = {
        totalMs: 0, peak: 0, rows: 0, tooHotLine: 0, tooLongLine: 0, tooHot: [], tooLong: [],
        points: [{ t: 0, v: startDc, wait: false }], lineFrom: new Map(), lineTo: new Map(), lineMs: new Map(),
    };

    if (profile.p106 !== 0 && profile.p106 < hi) {
        hi = profile.p106;
    }
    out.hi = hi;
    profile.steps.forEach((s, i) => {
        const raw = stepMs(s, from);
        const d = Math.min(raw, UINT32_MAX);

        if (i === 0 || s.line !== profile.steps[i - 1].line) {
            out.rows++;
            out.lineFrom.set(s.line, from);
        }
        /* a K107 is two steps of one line and one target: the line goes into tooHot and tooLong once */
        if (raw > UINT32_MAX) {
            out.tooLongLine ||= s.line;
            if (out.tooLong.at(-1)?.line !== s.line) {
                out.tooLong.push({ line: s.line });
            }
        }
        if (s.kind === KIND.RAMP_RATE || s.kind === KIND.RAMP_TIME) {
            out.points.push({ t: total + d, v: s.target, wait: false });
        } else if (hasTarget(s.kind)) {
            out.points.push({ t: total, v: s.target, wait: s.kind === KIND.WAIT });
            if (d > 0) {
                out.points.push({ t: total + d, v: s.target, wait: false });
            }
        }
        total += d;
        out.lineMs.set(s.line, (out.lineMs.get(s.line) ?? 0) + d);
        if (hasTarget(s.kind)) {
            if (s.target > hi || (s.kind !== KIND.WAIT && s.target < minDc)) {
                out.tooHotLine ||= s.line;
                if (out.tooHot.at(-1)?.line !== s.line) {
                    out.tooHot.push({ line: s.line, target: s.target });
                }
            }
            if (s.target > out.peak) {
                out.peak = s.target;
            }
            from = s.target;
        }
        out.lineTo.set(s.line, from);
    });
    out.totalMs = Math.min(total, UINT32_MAX);
    return out;
}

/* ---- what the plate says ------------------------------------------------------------------------------------------ */

const degrees = (dc) => `${Math.round(dc) / 10}`;

/*
 * The program in input checked as the plate checks it before a start, with the plate at startDc and the module's
 * highest setpoint maxDc: the parse (with collect: every line), the plan, and
 *   words      what the plate's screen says of it, '' when it would start: "Bad program, line 5", "Line 2 asks too
 *              much heat", "Line 3 takes too long" (main.c program_block(), in its order)
 *   problems   every problem, by line: [{ line, reason, words }], reason in short words, words the plate's for it;
 *              the first is the plate's own
 */
export function check(input, { startDc = 250, maxDc = PLATE_MAX_DC, collect = true } = {}) {
    const parsed = parse(input, { collect });
    const plan = planOf(parsed.profile, startDc, MIN_DC, maxDc);
    const bad = (line) => `Bad program${line !== 0 ? `, line ${line}` : ''}`;
    const problems = parsed.problems.map((p) => ({ ...p, words: bad(p.line), parse: true }));
    const capped = parsed.profile.p106 !== 0 && parsed.profile.p106 < maxDc;

    for (const { line, target } of plan.tooHot) {
        const reason = target < MIN_DC
            ? `${degrees(target)} °C is below ${degrees(MIN_DC)} °C, the least the plate heats to`
            : capped ? `${degrees(target)} °C is above the P106 ceiling of ${degrees(parsed.profile.p106)} °C`
                : `${degrees(target)} °C is above ${degrees(maxDc)} °C, the most this module takes`;

        problems.push({ line, reason, words: `Line ${line} asks too much heat` });
    }
    for (const { line } of plan.tooLong) {
        problems.push({ line, reason: 'plans longer than the plate can count (49.7 days)',
            words: `Line ${line} takes too long` });
    }
    /* the plate's own first: a parse error stops it, then a target out of bounds, then a step too long */
    let words = '';

    if (!parsed.ok) {
        words = bad(parsed.errLine);
    } else if (plan.tooHotLine !== 0) {
        words = `Line ${plan.tooHotLine} asks too much heat`;
    } else if (plan.tooLongLine !== 0) {
        words = `Line ${plan.tooLongLine} takes too long`;
    }
    const first = problems.find((p) => p.words === words) ?? null;

    problems.sort((a, b) => (a === first ? -1 : b === first ? 1 : a.line - b.line));
    return { parsed, plan, words, problems };
}

/* ---- reading a line for the editor -------------------------------------------------------------------------------- */

/* The command of one line of text as the tokenizer reads it, null for a line with none (see parse()'s lines). */
export function tokenizeLine(text) {
    const buf = encoder.encode(text);

    return tokenize(buf, 0, buf.length);
}

/* The name P001 gives on a line of text: what the plate keeps (31 bytes at most) and the whole of it. */
export function nameOfLine(text) {
    const buf = encoder.encode(text);
    const c = tokenize(buf, 0, buf.length);

    if (c === null) {
        return { kept: '', full: '' };
    }
    const n = nameOf(buf, c);

    return { kept: decoder.decode(n.bytes), full: decoder.decode(n.full) };
}

/* The value of the last argument of the letter on a tokenized line, x1000; null when the line has none. */
export function argOf(cmd, letter) {
    const a = argGet(cmd, letter);

    return a.n !== 0 ? a.v : null;
}
