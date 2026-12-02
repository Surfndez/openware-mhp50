/*
 * The plate's command channel, a mirror of fw/app/scpi.h: change it together with that table. The Bluetooth transport
 * (the Nordic UART Service), the headers of the commands, the names of the values in their answers, the settings with
 * their ranges and steps, the error codes; the building of command lines and the parsing of answers. Also the few rules
 * of fw/app/main.c the app applies to what the plate sends (the temperature limits of a module, the step of the manual
 * setpoint), and the PDO texts of the iron's PD page. No DOM, no navigator: a native app takes this module as it is.
 *
 * Syntax (scpi.h), the words of the soldering station TS1C: a line ends in LF and carries one command or several
 * separated by ';', each with its full header; the header in the short form (the capitals below) or the long one;
 * parameters after a space, separated by ','; a string in double quotes, with no quote inside; a boolean ON, OFF, 1 or
 * 0; a block #<d><length><bytes>, d the count of digits of length. The answers of the queries (headers ending in '?')
 * of one line go out as one line ended by LF, separated by ';'; a block answer is #<d><length><bytes>; a query that
 * fails answers nothing in its place. An answer of several values is NAME=value pairs separated by ',', the names in
 * capitals, a text value in double quotes (a '"' in it goes out as '\''), a boolean ON or OFF. A command answers
 * nothing. What a command or a query could not do goes into the error queue, which SYSTem:ERRor? reads oldest first.
 * Answers come in the order of the commands. A number that does not exist is 9.91E37.
 */

/* The Nordic UART Service: what the phone writes into RX is the plate's input, its output comes in notifications of TX. */
export const NUS_SERVICE = '6e400001-b5a3-f393-e0a9-e50e24dcca9e';
export const NUS_RX = '6e400002-b5a3-f393-e0a9-e50e24dcca9e';
export const NUS_TX = '6e400003-b5a3-f393-e0a9-e50e24dcca9e';
/* The plate advertises the service and the name MHP50-XXXXXXXX, from its UID. */
export const NAME_PREFIX = 'MHP50';

/* The headers, long form with the short one in capitals. */
export const HEADER = Object.freeze({
    /* OpenWare,MHP50,<chip UID, 24 hex digits>,<build id of the image, 8 hex digits> */
    IDN: '*IDN?',
    /* <code>,"<text>", oldest first; 0,"No error" when the queue is empty */
    ERROR: 'SYSTem:ERRor?',
    /* A|B[,<ms>]: a press of the left or right button held for ms, 30 to 10000, 100 when left out; above 700 is long */
    KEY: 'SYSTem:KEY',
    /* the fault record of the application, NAME=value; an empty answer when none is recorded */
    FAULT: 'SYSTem:FAULt?',
    /* forget the fault record */
    FAULT_CLEAR: 'SYSTem:FAULt:CLEar',
    /* the log text written since this pipe's last LOG?, as a block of whole lines */
    LOG: 'LOG?',
    /* the whole log ring as a block */
    LOG_ALL: 'LOG:ALL?',
    /* what the plate is doing, NAME=value: the names of MEASURE */
    MEASURE: 'MEASure?',
    /* <C>: the setpoint of manual heating, whole C from 50 to the module's limit: what HEAT ON starts at, and the
     * setpoint of the manual heating going moves to it */
    TEMP: 'TEMPerature',
    /* that setpoint, whole C */
    TEMP_QUERY: 'TEMPerature?',
    /* ON: start manual heating at TEMPerature; OFF: stop the run going, manual or a program, as the right hold does */
    HEAT: 'HEAT',
    /* ON while a run goes, manual or a program; OFF otherwise */
    HEAT_QUERY: 'HEAT?',
    /* "<file>": start the program in this file of the disk, the name as MMEMory:CATalog? gives it */
    RUN: 'PROGram:RUN',
    /* every setting, NAME=value: the names of SETTINGS; SETTings:<NAME> <value> writes one, SETTings:<NAME>? reads it */
    SETTINGS: 'SETTings?',
    SETTING: 'SETTings',
    /* the USB-PD contract and the source's capabilities last received, NAME=value: CONTRACT_MV and CONTRACT_MA (0
     * without a contract), PDO_COUNT, then PDO1..PDOn, each the raw object as 0x and 8 hex digits (0x0001912C) */
    PD: 'PD?',
    /* <used bytes>,<free bytes>[,"<name>,,<size>"...]: the files of the root directory */
    CATALOG: 'MMEMory:CATalog?',
    /* "<name>": the whole file as one block */
    READ: 'MMEMory:DATA?',
    /* "<name>",<block>: write the file into the root directory, replacing one of that name; 1..64 bytes of name, at
     * most 4096 bytes */
    WRITE: 'MMEMory:DATA',
    /* "<name>": delete the file */
    DELETE: 'MMEMory:DELete',
    /* rewrite the volume into the empty stock one, losing every file on it */
    INIT: 'MMEMory:INITialize',
    /* <address>,<length>: bytes of the W25Q64 from address as one block, inside its 8 MiB */
    SPI: 'SPI:READ?',
});

/* The short form of a header: its capitals, digits and punctuation. */
export function short(header) {
    return header.replace(/[a-z]/g, '');
}

/* The number that does not exist; anything this big is taken for it. */
export const NAN_VALUE = 9.91e37;

/*
 * The values of MEASure?: the name on the wire and the app's name for it. The app's state of the plate (link.js
 * state.st) holds these, and manual, the answer of TEMPerature? read with it.
 */
export const MEASURE = Object.freeze([
    ['RUN', 'run'],                 /* RUN */
    ['MODULE', 'module'],           /* MODULES */
    ['TEMP', 'temp'],               /* the plate, C with one decimal; null when no plate is in the socket (an open
                                     * thermocouple: 500.0) */
    ['SETPOINT', 'setpoint'],       /* what the regulator drives now, C; null when nothing heats (no run, the end
                                     * screen, a K201 wait) */
    ['POWER', 'power'],             /* W the plate takes now, as the glass shows it; 0 when nothing heats */
    ['POWER_MAX', 'available'],     /* W the input can give, as the glass shows it */
    ['INPUT', 'input'],             /* INPUT_NAMES */
    ['VIN', 'vin'],                 /* mV of the input */
    ['FILE', 'file'],               /* the program file of the run going or of the one the end screen tells of; '' */
    ['STEP', 'step'],               /* the step going, from 1, as the title's "4/5" counts; 0 outside PROG */
    ['STEPS', 'steps'],             /* the steps of that program; 0 outside PROG */
    ['ELAPSED', 'elapsed'],         /* s since the run going started, or the length of the run on END; 0 otherwise */
    ['TITLE', 'title'],             /* the title of the screen now */
    ['MSG', 'message'],             /* the message bar now, its left part */
    ['MSG_RIGHT', 'right'],         /* the message bar now, its right part ('' when none) */
    ['BLOCK', 'block'],             /* why HEAT ON would be refused now, in the screen's words; '' when it would start */
]);

/* The values of MEASure? that are words or texts; the rest are numbers. */
const MEASURE_TEXTS = new Set(['run', 'module', 'input', 'file', 'title', 'message', 'right', 'block']);

/*
 * Values of RUN: nothing going, manual heating, a program, the screen that says how a run ended, the disk mode.
 */
export const RUN = Object.freeze({ IDLE: 'IDLE', HEAT: 'HEAT', PROG: 'PROG', END: 'END', DISK: 'DISK' });

/* Values of MODULE: nothing, the plates (PLATE: subtype unknown), the soldering iron adapters. */
export const MODULES = Object.freeze([
    'NONE', 'BS50', 'AL50', 'BS50_1', 'AL50_1', 'CP50', 'PLATE', 'SA80', 'SA115', 'SA210', 'SA245',
]);
const ADAPTERS = new Set(['SA80', 'SA115', 'SA210', 'SA245']);

/* Values of INPUT, as the app names them. */
export const INPUT_NAMES = Object.freeze({
    NONE: 'None',
    DC: 'DC jack',
    USB: 'USB-C, no PD',
    PD: 'USB-C PD',
});

/* The setpoints manual heating takes (fw/app/main.c MIN_DC, PLATE_MAX_DC, ADAPTER_MAX_DC), C. */
export const MIN_C = 50;

/* The highest setpoint of the module: 400 C for an iron adapter, 350 C for a plate or nothing in the socket. */
export function maxC(module) {
    return ADAPTERS.has(module) ? 400 : 350;
}

/* The step of the minus and plus of manual heating, C, as the plate's buttons (docs/UI.md 3). */
export const MANUAL_STEP_C = 5;

/* Manual heating is "At temperature" this close to its setpoint (fw/app/main.c MANUAL_TOL_DC), C. */
export const MANUAL_TOL_C = 2.0;

/*
 * The settings, in the order of SETTings?, with the name that reads and writes each (SETTings:<name>), the plate's own
 * label for it (fw/app/settings.c) and its range and step; the app holds a boolean one as 0 or 1. Each is applied at
 * once and stored, as the settings screen does it.
 */
export const SETTINGS = Object.freeze([
    { key: 'backlight', name: 'BACKLIGHT', label: 'Backlight', min: 1, max: 9, step: 1 },
    { key: 'beep', name: 'BEEP', label: 'Beep', bool: true },
    { key: 'dcW', name: 'DC_POWER', label: 'DC power', min: 36, max: 150, step: 1, unit: 'W' },
    /* 0 = the whole power of the contract */
    { key: 'pdW', name: 'PD_POWER', label: 'PD power', min: 0, max: 140, step: 1, unit: 'W' },
    { key: 'offset', name: 'TIP_OFFSET', label: 'Tip offset', min: -20, max: 20, step: 0.5, unit: 'C', decimals: 1 },
    { key: 'tilt', name: 'TILT', label: 'Tilt', bool: true },
    { key: 'preset1', name: 'PRESET_1', label: 'Preset 1', min: 50, max: 350, step: 5, unit: 'C' },
    { key: 'preset2', name: 'PRESET_2', label: 'Preset 2', min: 50, max: 350, step: 5, unit: 'C' },
    { key: 'preset3', name: 'PRESET_3', label: 'Preset 3', min: 50, max: 350, step: 5, unit: 'C' },
    { key: 'preset4', name: 'PRESET_4', label: 'Preset 4', min: 50, max: 350, step: 5, unit: 'C' },
]);
export const PRESET_KEYS = Object.freeze(['preset1', 'preset2', 'preset3', 'preset4']);

/* The error codes and the texts that go out with them (scpi.h). */
export const ERR = Object.freeze({
    NONE: 0,
    COMMAND: -100,
    SYNTAX: -102,
    PARAMETER_NOT_ALLOWED: -108,
    MISSING_PARAMETER: -109,
    UNDEFINED_HEADER: -113,
    BLOCK_DATA: -160,
    /* a start, a write of the disk or a setting refused during a run, or a command on the volume while the computer
     * owns it: "A run is going", "USB disk mode is on" */
    REFUSED_NOW: -200,
    /* a start the plate refuses, the text the words its own screen gives for it */
    REFUSED_START: -221,
    OUT_OF_RANGE: -222,
    ILLEGAL_VALUE: -224,
    MASS_STORAGE: -250,
    FILE_NOT_FOUND: -256,
    FILE_NAME: -257,
    QUEUE_OVERFLOW: -350,
    INPUT_OVERRUN: -363,
});
export const ERR_TEXT = Object.freeze({
    [ERR.NONE]: 'No error',
    [ERR.COMMAND]: 'Command error',
    [ERR.SYNTAX]: 'Syntax error',
    [ERR.PARAMETER_NOT_ALLOWED]: 'Parameter not allowed',
    [ERR.MISSING_PARAMETER]: 'Missing parameter',
    [ERR.UNDEFINED_HEADER]: 'Undefined header',
    [ERR.BLOCK_DATA]: 'Block data error',
    [ERR.OUT_OF_RANGE]: 'Data out of range',
    [ERR.ILLEGAL_VALUE]: 'Illegal parameter value',
    [ERR.MASS_STORAGE]: 'Mass storage error',
    [ERR.FILE_NOT_FOUND]: 'File name not found',
    [ERR.FILE_NAME]: 'File name error',
    [ERR.QUEUE_OVERFLOW]: 'Queue overflow',
    [ERR.INPUT_OVERRUN]: 'Input buffer overrun',
});
export const RUN_GOING = 'A run is going';
export const DISK_MODE_ON = 'USB disk mode is on';

/*
 * What the owner reads of an error: the texts of -200 and -221 are the plate's own words and stand as they are; a
 * generic SCPI text gets its code after it.
 */
export function errorWords(e) {
    return e.code === ERR.REFUSED_NOW || e.code === ERR.REFUSED_START ? e.text : `${e.text} (${e.code})`;
}

/* ---- building lines ------------------------------------------------------------------------------------------------ */

/* A string parameter: in double quotes; a name with a quote in it cannot be sent. */
export function quote(s) {
    return `"${s}"`;
}

export const cmd = Object.freeze({
    idn: () => short(HEADER.IDN),
    error: () => short(HEADER.ERROR),
    key: (button, ms) => `${short(HEADER.KEY)} ${button}${ms === undefined ? '' : `,${Math.round(ms)}`}`,
    measure: () => short(HEADER.MEASURE),
    temp: (c) => `${short(HEADER.TEMP)} ${Math.round(c)}`,
    tempQuery: () => short(HEADER.TEMP_QUERY),
    heatOn: () => `${short(HEADER.HEAT)} ON`,
    heatOff: () => `${short(HEADER.HEAT)} OFF`,
    heatQuery: () => short(HEADER.HEAT_QUERY),
    run: (file) => `${short(HEADER.RUN)} ${quote(file)}`,
    settings: () => short(HEADER.SETTINGS),
    pd: () => short(HEADER.PD),
    catalog: () => short(HEADER.CATALOG),
    read: (name) => `${short(HEADER.READ)} ${quote(name)}`,
    delete: (name) => `${short(HEADER.DELETE)} ${quote(name)}`,
    init: () => short(HEADER.INIT),

    /* The command that writes setting s (an entry of SETTINGS) as v. */
    setting(s, v) {
        const value = s.bool ? (v ? 'ON' : 'OFF') : s.decimals ? v.toFixed(s.decimals) : String(Math.round(v));

        return `${short(HEADER.SETTING)}:${s.name} ${value}`;
    },

    /* Several commands in one line. */
    join: (...lines) => lines.join(';'),
});

/* The bytes of the line that writes a file: the header, the name and the bytes as a block, LF. */
export function writeLine(name, bytes) {
    const len = String(bytes.length);
    const head = new TextEncoder().encode(`${short(HEADER.WRITE)} ${quote(name)},#${len.length}${len}`);
    const out = new Uint8Array(head.length + bytes.length + 1);

    out.set(head);
    out.set(bytes, head.length);
    out[out.length - 1] = 0x0A;
    return out;
}

/* ---- parsing answers ----------------------------------------------------------------------------------------------- */

/* text split at each sep outside double quotes, the quotes kept. */
function splitOutside(text, sep) {
    const out = [];
    let cur = '';
    let quoted = false;

    for (const ch of text) {
        if (ch === '"') {
            quoted = !quoted;
        }
        if (ch === sep && !quoted) {
            out.push(cur);
            cur = '';
        } else {
            cur += ch;
        }
    }
    out.push(cur);
    return out;
}

/* A value with its quotes and the blanks around it taken off. */
function unquoted(s) {
    const t = s.trim();

    return t.length >= 2 && t.startsWith('"') && t.endsWith('"') ? t.slice(1, -1) : t;
}

/* The answers of the queries of one line, in their order: the line split at the ';' outside quotes. */
export function splitAnswers(line) {
    return splitOutside(line, ';').map((s) => s.trim());
}

/* The fields of an answer: split at the commas outside quotes, the quotes taken off, blanks around them too. */
export function splitFields(answer) {
    return splitOutside(answer, ',').map(unquoted);
}

/* The NAME=value pairs of an answer as an object, the quotes of a text taken off. */
export function parsePairs(answer) {
    const out = {};

    for (const pair of splitOutside(answer, ',')) {
        const eq = pair.indexOf('=');

        if (eq > 0) {
            out[pair.slice(0, eq).trim().toUpperCase()] = unquoted(pair.slice(eq + 1));
        }
    }
    return out;
}

/* A number; null for 9.91E37 and for what is not a number. */
export function number(s) {
    const v = s === undefined || String(s).trim() === '' ? NaN : Number(s);

    return Number.isFinite(v) && Math.abs(v) < NAN_VALUE * 0.99 ? v : null;
}

/* A boolean answer: 1 for ON (or 1), 0 for OFF (or 0), null for anything else. */
export function boolean(s) {
    return { ON: 1, OFF: 0, 1: 1, 0: 0 }[String(s ?? '').trim().toUpperCase()] ?? null;
}

/* *IDN?: { maker, model, uid, build }, or null if the answer has not four fields. */
export function parseIdn(answer) {
    const f = splitFields(answer);

    return f.length >= 4 ? { maker: f[0], model: f[1], uid: f[2], build: f[3] } : null;
}

/* SYSTem:ERRor?: { code, text }, or null if the answer is not an error. */
export function parseError(answer) {
    const m = /^\s*([+-]?\d+)\s*,\s*"(.*)"\s*$/.exec(answer);

    return m ? { code: Number(m[1]), text: m[2] } : null;
}

/* MEASure?: an object of the app's names of MEASURE, or null if a name is missing. */
export function parseMeasure(answer) {
    const pairs = parsePairs(answer);

    if (MEASURE.some(([name]) => !(name in pairs))) {
        return null;
    }
    const st = {};

    for (const [name, key] of MEASURE) {
        st[key] = MEASURE_TEXTS.has(key) ? pairs[name] : number(pairs[name]);
    }
    for (const key of ['power', 'available', 'vin', 'step', 'steps', 'elapsed']) {
        st[key] ??= 0;
    }
    return st;
}

/* SETTings?: an object keyed by SETTINGS' keys, a boolean as 0 or 1, or null if a name is missing. */
export function parseSettings(answer) {
    const pairs = parsePairs(answer);

    if (SETTINGS.some((s) => !(s.name in pairs))) {
        return null;
    }
    const config = {};

    for (const s of SETTINGS) {
        config[s.key] = (s.bool ? boolean(pairs[s.name]) : number(pairs[s.name])) ?? 0;
    }
    return config;
}

/* MMEMory:CATalog?: { used, free, files: [{ name, size }] }, or null. A name may hold commas: the size is after the last. */
export function parseCatalog(answer) {
    const f = splitFields(answer);

    if (f.length < 2) {
        return null;
    }
    const files = [];

    for (const entry of f.slice(2)) {
        const sizeAt = entry.lastIndexOf(',');
        const typeAt = entry.lastIndexOf(',', sizeAt - 1);

        if (typeAt > 0) {
            files.push({ name: entry.slice(0, typeAt), size: Number(entry.slice(sizeAt + 1)) || 0 });
        }
    }
    return { used: Number(f[0]) || 0, free: Number(f[1]) || 0, files };
}

/* The files a program can be run from: .gcode, without the ._ files a Mac leaves next to every file it copies. */
export function programFiles(files) {
    return files.filter((f) => /\.gcode$/i.test(f.name) && !f.name.startsWith('._'));
}

/* PD?: { mv, ma, pdos: [u32] } (mv and ma 0 without a contract), or null if the contract is missing. */
export function parsePd(answer) {
    const pairs = parsePairs(answer);

    if (!('CONTRACT_MV' in pairs) || !('CONTRACT_MA' in pairs)) {
        return null;
    }
    const pdos = [];

    for (let i = 1; i <= (Number(pairs.PDO_COUNT) || 0); i++) {
        const hex = pairs[`PDO${i}`];

        if (/^(0x)?[0-9a-f]{1,8}$/i.test(hex ?? '')) {
            pdos.push(parseInt(hex, 16) >>> 0);
        }
    }
    return { mv: Number(pairs.CONTRACT_MV) || 0, ma: Number(pairs.CONTRACT_MA) || 0, pdos };
}

/* ---- texts --------------------------------------------------------------------------------------------------------- */

/* v, in thousandths, with at most two decimals and without trailing zeros: 3000 is "3", 3250 "3.25", 1500 "1.5" (put_milli()). */
export function formatMilli(v) {
    const hundredths = Math.trunc((v % 1000) / 10);
    let s = String(Math.trunc(v / 1000));

    if (hundredths !== 0) {
        s += `.${Math.trunc(hundredths / 10)}`;
        if (hundredths % 10 !== 0) {
            s += String(hundredths % 10);
        }
    }
    return s;
}

/* The kinds of a source PDO, bits 31..30 (pd_msg.h). */
const PDO_FIXED = 0;
const PDO_BATTERY = 1;
const PDO_AUGMENTED = 3;

/* A source PDO as text: a fixed one "9V 3A", a PPS one "PPS 3.3-21V 3A", the other kinds by name (put_pdo()). */
export function formatPdo(pdo) {
    const p = pdo >>> 0;

    switch (p >>> 30) {
    case PDO_FIXED:
        return `${formatMilli(((p >>> 10) & 0x3FF) * 50)}V ${formatMilli((p & 0x3FF) * 10)}A`;
    case PDO_AUGMENTED:
        if (((p >>> 28) & 3) !== 0) {
            return 'AVS';
        }
        return `PPS ${formatMilli(((p >>> 8) & 0xFF) * 100)}-${formatMilli(((p >>> 17) & 0xFF) * 100)}V `
            + `${formatMilli((p & 0x7F) * 50)}A`;
    case PDO_BATTERY:
        return 'BAT';
    default:
        return 'VAR';
    }
}
