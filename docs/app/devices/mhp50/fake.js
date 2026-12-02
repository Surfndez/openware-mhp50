/*
 * A fake plate for development and demos (?demo=<state>): the transport link.js takes, behind which a plate speaks
 * the same SCPI as fw/app/scpi.h (protocol.js) and heats by a simple model, so every screen and page can be looked
 * at, and screenshot, without the plate.
 *
 * The model: a plate of HEAT_J_PER_C over the room, losing LOSS_W_PER_C of its rise; the regulator gives it the power
 * that holds the setpoint plus GAIN_W_PER_C of the error, up to what the input can give. Programs run as the plate
 * runs them, cut down (fw/app/profile.c): a ramp moves the setpoint by time and then waits, inside the tolerance, for
 * its settle; a hold waits for its target and its settle, then counts; a K201 turns the heater off until the plate is
 * down to its target; the rest takes no time. The words are the plate's own (fw/app/main.c); a program the plate would
 * not start (gcode.js check(): a bad line, a step too hot or too long) is refused with them. The disk holds the three
 * programs of profiles/, copied here because docs/ is all GitHub Pages serves, and the files a run and a Mac leave;
 * MMEMory:DATA and MMEMory:DELete write and delete them as on the plate, refused during a run.
 *
 * A state is where the plate is at the connect: its history before it is run through the model at once, unseen, and
 * from the connect the plate goes on in real time. A line may carry several commands separated by ';', and the answers
 * of its queries go out as one line separated by ';', in notifications of 20 bytes, as at the least MTU.
 */

import { check, maxDcOf } from './gcode.js';
import {
    ERR, ERR_TEXT, HEADER, MEASURE, NUS_RX, NUS_SERVICE, NUS_TX, RUN, RUN_GOING, SETTINGS, MIN_C, MANUAL_TOL_C, maxC,
} from './protocol.js';

const AMBIENT_C = 24;
const HEAT_J_PER_C = 28;
const LOSS_W_PER_C = 0.22;
const GAIN_W_PER_C = 12;
const STEP_S = 0.25;                /* the model's time step */
const NOTIFY_BYTES = 20;
const ERROR_QUEUE = 8;
const VOLUME_BYTES = 2 * 1024 * 1024;   /* the volume, W25Q64 0x400000-0x5FFFFF */
const CLUSTER = 4096;
const MAX_FILE = 4096;
const BAR_CHARS = 26;               /* fw/app/screen.h SCREEN_BAR_CHARS */
const SLOW_S = 300;                 /* a step gives up this long after its planned time and its settle (profile.c) */

/* profiles/leadfree.gcode, leaded.gcode and dry.gcode as they are. */
const LEADFREE = `; Lead-free solder paste SAC305, which melts at 217 C, on the plate.
; The windows this sits in the middle of: soak 150-200 C for 60-120 s,
; peak 235-250 C, 30-90 s above the melting point, ramp at most 3 C/s.
P001 Lead-free 245C
P150 D3             ; 3.0 C, wider than the overshoot at a step boundary
M150 R255 G80 B0    ; amber: warming up
K203 S150 C90       ; preheat to 150 C, about 1.4 C/s
K203 S180 C90       ; soak 150 -> 180 C, the flux does its work
M150 R255 G0 B0     ; red: the solder is about to melt
K203 S245 C70       ; through the melting point up to the peak
K107 S245 C45       ; hold the peak, 45 s of melted solder
K150                ; the board is soldered
M150 R0 G0 B255     ; blue: the heater is off, it cools from here on
M200 S100           ; the fan up
K201 S60            ; wait until the plate is down to 60 C
K150                ; cool enough to pick up
M200 S0             ; the fan back to the curve of the module
`;
const LEADED = `; Leaded solder paste Sn63Pb37, which melts at 183 C, on the plate.
; The windows this sits in the middle of: soak 140-170 C for 60-90 s,
; peak 205-225 C, 30-60 s above the melting point, ramp at most 2 C/s.
P001 Leaded 215C
P150 D3
M150 R255 G80 B0    ; amber: warming up
K203 S120 C80       ; preheat to 120 C
K203 S160 C80       ; soak 120 -> 160 C
M150 R255 G0 B0     ; red: the solder is about to melt
K203 S215 C60       ; through the melting point up to the peak
K107 S215 C40       ; hold the peak, 40 s of melted solder
K150                ; the board is soldered
M150 R0 G0 B255     ; blue: the heater is off, it cools from here on
M200 S100           ; the fan up
K201 S60            ; wait until the plate is down to 60 C
K150                ; cool enough to pick up
M200 S0             ; the fan back to the curve of the module
`;
const DRY = `; Drying a board before it is soldered: IPC-1601 bakes a board at 100-125 C,
; and an hour is the practical least for a small one on a plate that heats
; it from below only.
P001 Dry 110C 1h
P150 D3
M150 R255 G80 B0    ; amber: warming up
K203 S110 M3        ; up to 110 C in three minutes
M150 R255 G0 B0     ; red: hot, it stays that way for an hour
K107 S110 M60       ; hold it there for an hour
K150                ; the board is dry
`;

/* A fixed source PDO (pd_msg.h): voltage in 50 mV, current in 10 mA; a PPS one in 100 mV and 50 mA. */
const fixed = (mv, ma) => (((mv / 50) << 10) | (ma / 10)) >>> 0;
const pps = (minMv, maxMv, ma) => ((3 << 30) | ((maxMv / 100) << 17) | ((minMv / 100) << 8) | (ma / 50)) >>> 0;

/* A 100 W charger: 5, 9, 12, 15 V 3 A, 20 V 5 A and PPS 3.3-21 V 5 A; the plate takes 20 V 5 A. */
const CHARGER = {
    mv: 20000, ma: 5000,
    pdos: [fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 5000),
        pps(3300, 21000, 5000)],
};

/*
 * The states: the input (DC with its volts, or PD with the charger's contract), and what happened before the connect,
 * a list of [second, action] run through the model; lead, the seconds of history.
 */
const STATES = {
    /* no plate in reach */
    nolink: null,
    /* cold, on the DC jack, nothing going */
    idle: { input: 'DC', lead: 0, actions: [] },
    /* manual heating to 215 C on a PD charger, started 40 s before */
    heat: { input: 'PD', lead: 40, actions: [[0, (p) => { p.manual = 215; p.heatOn(); }]] },
    /* the lead-free program on the DC jack, in its soak */
    prog: { input: 'DC', lead: 150, actions: [[0, (p) => p.runProgram('leadfree.gcode')]] },
    /* the lead-free program done, the plate cooling on */
    end: { input: 'DC', lead: 'end', actions: [[0, (p) => p.runProgram('leadfree.gcode')]] },
};

/* s as "42 s" under 100 s, else "7 min" (put_span()). */
function span(s) {
    s = Math.max(0, Math.round(s));
    return s < 100 ? `${s} s` : `${Math.round(s / 60)} min`;
}

/* s as "1:35" (put_mmss()). */
function mmss(s) {
    s = Math.max(0, Math.ceil(s));
    return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;
}

/* The steps of a program, one a G-code line that carries one, and its fields; null for a text with no step. */
function parseProgram(text) {
    const prog = { name: '', tol: 2.0, settleRamp: 5, settleHold: 20, rows: [] };

    for (const raw of text.split(/\r?\n/)) {
        const line = raw.replace(/;.*/, '').trim();
        const [word = '', ...args] = line.split(/\s+/);
        const arg = (letter) => {
            const a = args.find((x) => x[0]?.toUpperCase() === letter);

            return a ? Number(a.slice(1)) : null;
        };
        const secs = () => (arg('H') ?? 0) * 3600 + (arg('M') ?? 0) * 60 + (arg('C') ?? 0);

        switch (word.toUpperCase()) {
        case 'P001':
            prog.name = line.slice(4).trim();
            break;
        case 'P150':
            prog.tol = arg('D') ?? prog.tol;
            break;
        case 'P151':
            prog.settleRamp = arg('C') ?? prog.settleRamp;
            break;
        case 'P152':
            prog.settleHold = arg('C') ?? prog.settleHold;
            break;
        case 'K203':
            prog.rows.push({ kind: 'ramp', target: arg('S'), secs: secs(), rate: arg('R') });
            break;
        case 'K107':
            prog.rows.push({ kind: 'hold', target: arg('S'), secs: secs() });
            break;
        case 'K201':
            prog.rows.push({ kind: 'wait', target: arg('S') });
            break;
        case 'K150':
        case 'M150':
        case 'M200':
            prog.rows.push({ kind: 'instant' });
            break;
        default:
            break;
        }
    }
    return prog.rows.length !== 0 ? prog : null;
}

function createPlate(input) {
    const files = new Map([
        ['leadfree.gcode', LEADFREE], ['leaded.gcode', LEADED], ['dry.gcode', DRY],
        ['._leadfree.gcode', '\0'.repeat(4096)], ['RUNLOG.TXT', 'run log\n'.repeat(900)],
    ].map(([name, text]) => [name, new TextEncoder().encode(text)]));
    const p = {
        t: 0,                       /* model seconds */
        module: 'BS50_1',
        temp: AMBIENT_C + 0.3,
        input,
        pd: input === 'PD' ? CHARGER : { mv: 0, ma: 0, pdos: [] },
        config: { backlight: 7, beep: 1, dcW: 90, pdW: 0, offset: 0, tilt: 1, preset1: 100, preset2: 150, preset3: 215,
            preset4: 245 },
        files,
        run: RUN.IDLE,
        manual: 100,                /* TEMPerature: what HEAT ON starts at, and what manual heating drives */
        power: 0,
        runStart: 0,
        prog: null,                 /* the program going: { prog, file, idx, t0, from, settle, holding, holdLeft } */
        endTitle: '',
        endMsg: '',
        endFile: '',
        endElapsed: 0,
    };

    p.vin = () => (p.input === 'DC' ? 24000 - Math.round(p.power * 3) : p.input === 'PD' ? p.pd.mv - Math.round(p.power * 2) : 5000);

    p.available = () => {
        if (p.input === 'DC') {
            return p.config.dcW;
        }
        if (p.input === 'PD') {
            const contract = Math.round(p.pd.mv * p.pd.ma / 1e6);

            return p.config.pdW === 0 ? contract : Math.min(p.config.pdW, contract);
        }
        return 0;
    };

    /* Why manual heating would not start now, in the screen's words (start_block()). */
    p.block = () => {
        if (p.run === RUN.DISK) {
            return 'USB disk mode is on';
        }
        if (p.module === 'NONE') {
            return 'Put a plate on to start';
        }
        if (p.input === 'USB' || p.input === 'NONE') {
            return 'USB power cannot heat';
        }
        return p.vin() < 8000 ? 'Power too low to heat' : '';
    };

    function end(title, msg) {
        p.endTitle = title;
        p.endMsg = msg;
        p.endFile = p.prog?.file ?? '';
        p.endElapsed = p.t - p.runStart;
        p.run = RUN.END;
        p.prog = null;
    }

    p.heatOn = () => {
        if (p.run !== RUN.HEAT) {
            p.runStart = p.t;
        }
        p.run = RUN.HEAT;
    };

    p.runProgram = (file) => {
        const prog = parseProgram(new TextDecoder().decode(files.get(file)));

        p.run = RUN.PROG;
        p.runStart = p.t;
        p.prog = { prog, file, idx: 0, from: p.temp, steps: prog.rows.length };
        enterStep(p.prog);
    };

    p.stop = () => {
        if (p.run === RUN.HEAT || p.run === RUN.PROG) {
            end('Stopped by hand', `Ran ${span(p.t - p.runStart)}`);
        }
    };

    /* The planned seconds left of the program from step r on, the step going counted from where it is. */
    function plannedLeft(r) {
        let left = 0;

        p.prog.prog.rows.forEach((row, i) => {
            if (i < r.idx || (row.kind !== 'ramp' && row.kind !== 'hold')) {
                return;
            }
            if (i > r.idx) {
                left += row.secs;
            } else if (row.kind === 'ramp') {
                left += Math.max(0, row.secs - (p.t - r.t0));
            } else {
                left += r.holding ? r.holdLeft : row.secs;
            }
        });
        return left;
    }

    /* The step r.idx begins: a ramp by rate gets its time from where it starts, a hold its time to count. */
    function enterStep(r) {
        const row = r.prog.rows[r.idx];

        r.t0 = p.t;
        r.settle = 0;
        r.holding = false;
        if (row?.kind === 'ramp' && row.rate !== null) {
            row.secs = row.rate === 0 ? 0 : Math.abs(row.target - r.from) / row.rate * 3600;
        }
        r.holdLeft = row?.kind === 'hold' ? row.secs : 0;
    }

    function nextStep(r) {
        r.from = r.prog.rows[r.idx].target ?? r.from;
        r.idx++;
        enterStep(r);
    }

    /* The program's setpoint now, and its phase for the words; moves it on. null: the heater off. */
    function programTick(dt) {
        const r = p.prog;

        while (r.idx < r.prog.rows.length && r.prog.rows[r.idx].kind === 'instant') {
            nextStep(r);
        }
        if (r.idx >= r.prog.rows.length) {
            const name = (r.prog.name || r.file).slice(0, BAR_CHARS - 8);

            end(`${name} is done`, `Took ${span(p.t - p.runStart)}`);
            return null;
        }
        const row = r.prog.rows[r.idx];
        const e = p.t - r.t0;
        const inside = Math.abs(p.temp - row.target) <= r.prog.tol;

        r.target = row.target;
        if (row.kind === 'wait') {
            r.phase = 'wait';
            if (p.temp <= row.target) {
                nextStep(r);
            }
            return null;
        }
        if (row.kind === 'ramp') {
            const sp = row.secs > 0 ? r.from + (row.target - r.from) * Math.min(1, e / row.secs) : row.target;

            if (e < row.secs) {
                r.phase = 'move';
            } else if (inside) {
                r.phase = 'settle';
                r.settle += dt;
                r.left = r.prog.settleRamp - r.settle;
                if (r.settle >= r.prog.settleRamp) {
                    nextStep(r);
                }
            } else {
                r.phase = 'reach';
                r.settle = 0;
                r.left = row.secs + SLOW_S + r.prog.settleRamp - e;
                if (r.left <= 0) {
                    end(`Step ${r.idx + 1} was too slow`, `It stuck at ${Math.round(p.temp)}C`);
                    return null;
                }
            }
            return sp;
        }
        /* a hold: the target at once, then its settle, then its time */
        if (r.holding) {
            r.phase = 'hold';
            r.holdLeft -= dt;
            r.left = r.holdLeft;
            if (r.holdLeft <= 0) {
                nextStep(r);
            }
        } else if (inside) {
            r.phase = 'settle';
            r.settle += dt;
            r.left = r.prog.settleHold - r.settle;
            r.holding = r.settle >= r.prog.settleHold;
        } else {
            r.phase = 'reach';
            r.settle = 0;
            r.left = SLOW_S + r.prog.settleHold - e;
        }
        return row.target;
    }

    /* The setpoint the regulator drives now; null when nothing heats. */
    function setpoint(dt) {
        if (p.run === RUN.HEAT) {
            return p.manual;
        }
        return p.run === RUN.PROG ? programTick(dt) : null;
    }

    /* One step of the model. */
    p.step = (dt) => {
        const sp = setpoint(dt);

        p.sp = sp;
        p.power = sp === null ? 0
            : Math.max(0, Math.min(p.available(), GAIN_W_PER_C * (sp - p.temp) + LOSS_W_PER_C * (sp - AMBIENT_C)));
        p.temp += (p.power - LOSS_W_PER_C * (p.temp - AMBIENT_C)) / HEAT_J_PER_C * dt;
        p.t += dt;
    };

    /* The words of the screen now: title, message, its right part (main.c build_screen()). */
    p.words = () => {
        switch (p.run) {
        case RUN.HEAT: {
            const words = p.temp > p.manual + MANUAL_TOL_C ? `Cooling to ${p.manual}C`
                : p.temp < p.manual - MANUAL_TOL_C ? `Heating to ${p.manual}C` : 'At temperature';

            return ['Manual heating', words, `for ${span(p.t - p.runStart)}`];
        }
        case RUN.PROG: {
            const r = p.prog;
            const left = plannedLeft(r);
            const leftWords = left >= 1 ? `${span(left)} left` : '';
            const title = (r.prog.name || r.file).slice(0, BAR_CHARS);

            switch (r.phase) {
            case 'wait':
                return [title, `Cooling to ${r.target}C`, ''];
            case 'reach':
                return [title, `Reaching ${r.target}C`, `stops ${mmss(r.left)}`];
            case 'settle':
                return [title, `Settling, ${Math.ceil(r.left)} s`, leftWords];
            case 'hold':
                return [title, `Holding, ${Math.ceil(r.left)} s`, leftWords];
            default:
                return [title, `${r.target >= r.from ? 'Warming' : 'Cooling'} to ${r.target}C`, leftWords];
            }
        }
        case RUN.END:
            return [p.endTitle, p.endMsg, ''];
        case RUN.DISK:
            return ['USB disk', 'The computer has the disk', ''];
        default:
            return ['Manual heating', 'Pick a temperature', ''];
        }
    };

    /* The row of the step going, from 1, as the plate's title counts it. */
    p.stepOf = () => (p.run === RUN.PROG ? Math.min(p.prog.idx + 1, p.prog.steps) : 0);

    return p;
}

/* The parameters of a command, split at the commas outside quotes, a string still in its quotes. */
function parameters(text) {
    const out = [];
    let cur = '';
    let quoted = false;

    if (text.trim() === '') {
        return out;
    }
    for (const ch of text) {
        if (ch === '"') {
            quoted = !quoted;
        }
        if (ch === ',' && !quoted) {
            out.push(cur.trim());
            cur = '';
        } else {
            cur += ch;
        }
    }
    out.push(cur.trim());
    return out;
}

/* A header as typed against one of the table (long form, the short one in capitals): matches either form, any case. */
function headerMatches(pattern, given) {
    const query = pattern.endsWith('?');
    let g = given.startsWith(':') ? given.slice(1) : given;

    if (g.endsWith('?') !== query) {
        return false;
    }
    if (query) {
        g = g.slice(0, -1);
    }
    const parts = (query ? pattern.slice(0, -1) : pattern).split(':');
    const typed = g.split(':');

    return parts.length === typed.length && parts.every((part, i) => {
        const t = typed[i].toUpperCase();

        return t === part.replace(/[a-z]/g, '').toUpperCase() || t === part.toUpperCase();
    });
}

/*
 * Where a block that starts at bytes[i] ('#', then the count of digits and the length) ends; -1 when it is not all
 * there yet, i itself when bytes[i] does not start a block.
 */
function blockEnd(bytes, i) {
    const d = bytes[i + 1] - 0x30;

    if (bytes[i] !== 0x23 || !(d >= 1 && d <= 9)) {
        return i;
    }
    if (bytes.length < i + 2 + d) {
        return -1;
    }
    const end = i + 2 + d + Number(String.fromCharCode(...bytes.slice(i + 2, i + 2 + d)));

    return end <= bytes.length ? end - 1 : -1;
}

/* The commands of a line: split at the ';' outside quotes and outside blocks. */
function commands(bytes) {
    const out = [];
    let quoted = false;
    let from = 0;

    for (let i = 0; i < bytes.length; i++) {
        if (bytes[i] === 0x22) {
            quoted = !quoted;
        } else if (!quoted && bytes[i] === 0x23) {
            i = Math.max(i, blockEnd(bytes, i));
        } else if (!quoted && bytes[i] === 0x3B) {
            out.push(bytes.subarray(from, i));
            from = i + 1;
        }
    }
    out.push(bytes.subarray(from));
    return out;
}

/* The transport of the state named, or null if there is no such state. */
export function createFakeTransport(name) {
    if (!Object.hasOwn(STATES, name)) {
        return null;
    }
    const spec = STATES[name];
    const plate = spec && createPlate(spec.input);
    const errors = [];
    let input = [];                 /* bytes of a line not complete yet */
    let notifyCb = null;
    let t0 = null;                  /* when real time began for the model: the first connect */
    let lead = 0;
    let logSent = 0;                /* the log lines LOG? has given */

    /* The history before the connect, through the model at once. */
    if (plate) {
        const actions = [...spec.actions];

        for (;;) {
            while (actions.length !== 0 && actions[0][0] <= plate.t) {
                actions.shift()[1](plate);
            }
            if (spec.lead === 'end' ? plate.run === RUN.END && plate.t - plate.runStart - plate.endElapsed > 20
                : plate.t >= spec.lead) {
                break;
            }
            if (plate.t > 4 * 3600) {
                throw new Error(`demo ${name}: the history never reaches its state`);
            }
            plate.step(STEP_S);
        }
        lead = plate.t;
    }

    /* The model up to now. */
    function advance() {
        const target = lead + (performance.now() - t0) / 1000;

        while (plate.t + STEP_S <= target) {
            plate.step(STEP_S);
        }
    }

    function fail(code, text = ERR_TEXT[code]) {
        if (errors.length >= ERROR_QUEUE) {
            errors[ERROR_QUEUE - 1] = { code: ERR.QUEUE_OVERFLOW, text: ERR_TEXT[ERR.QUEUE_OVERFLOW] };
        } else {
            errors.push({ code, text });
        }
    }

    /* Bytes out, in notifications of NOTIFY_BYTES, each a little after the one before. */
    function reply(bytes) {
        let delay = 15;

        for (let i = 0; i < bytes.length; i += NOTIFY_BYTES) {
            const piece = bytes.slice(i, i + NOTIFY_BYTES);

            setTimeout(() => notifyCb?.(piece), delay);
            delay += 2;
        }
    }

    /* bytes as a block answer, #<d><length><bytes>. */
    function block(bytes) {
        const len = String(bytes.length);
        const head = new TextEncoder().encode(`#${len.length}${len}`);
        const out = new Uint8Array(head.length + bytes.length);

        out.set(head);
        out.set(bytes, head.length);
        return out;
    }

    const running = () => plate.run === RUN.HEAT || plate.run === RUN.PROG;
    const num = (s) => (s !== undefined && /^[+-]?\d+(\.\d+)?$/.test(s.trim()) ? Number(s) : null);
    const bool = (s) => ({ ON: 1, OFF: 0, 1: 1, 0: 0 })[String(s).trim().toUpperCase()] ?? null;
    const unquote = (s) => {
        const m = /^\s*"([^"]*)"\s*$/.exec(s ?? '');

        return m ? m[1] : null;
    };
    /* a text value: in double quotes, a '"' in it as '\'' */
    const text = (s) => `"${s.replaceAll('"', "'")}"`;

    function measure() {
        const [title, message, right] = plate.words();
        const r = plate.run;
        /* the glass's title and its right part, the module of manual heating or the step of a program, in one, as
           main.c put_bar() joins them */
        const titleRight = r === RUN.HEAT ? plate.module
            : r === RUN.PROG ? `${plate.stepOf()}/${plate.prog.steps}` : '';
        /* manual heating drives TEMPerature from the command on; a program its own setpoint, from its last step */
        const sp = r === RUN.HEAT ? plate.manual : r === RUN.PROG ? plate.sp ?? null : null;
        const v = {
            RUN: r,
            MODULE: plate.module,
            TEMP: plate.temp.toFixed(1),
            SETPOINT: sp === null ? '9.91E37' : sp.toFixed(1),
            POWER: Math.round(plate.power),
            POWER_MAX: plate.available(),
            INPUT: plate.input,
            VIN: plate.vin(),
            FILE: text(r === RUN.PROG ? plate.prog.file : r === RUN.END ? plate.endFile : ''),
            STEP: plate.stepOf(),
            STEPS: r === RUN.PROG ? plate.prog.steps : 0,
            ELAPSED: Math.round(r === RUN.END ? plate.endElapsed : running() ? plate.t - plate.runStart : 0),
            TITLE: text(titleRight ? `${title.slice(0, BAR_CHARS - titleRight.length - 1)} ${titleRight}` : title),
            MSG: text(message),
            MSG_RIGHT: text(right),
            BLOCK: text(plate.block()),
        };

        return MEASURE.map(([n]) => `${n}=${v[n]}`).join(',');
    }

    const settingValue = (s) => {
        const v = plate.config[s.key];

        return s.bool ? (v ? 'ON' : 'OFF') : s.decimals ? v.toFixed(s.decimals) : String(v);
    };

    function pd() {
        const pdos = plate.pd.pdos.map((x, i) => `PDO${i + 1}=0x${x.toString(16).toUpperCase().padStart(8, '0')}`);

        return [`CONTRACT_MV=${plate.pd.mv}`, `CONTRACT_MA=${plate.pd.ma}`, `PDO_COUNT=${pdos.length}`, ...pdos].join(',');
    }

    function catalog() {
        let used = 0;
        const entries = [];

        for (const [n, bytes] of plate.files) {
            used += Math.ceil(bytes.length / CLUSTER) * CLUSTER;
            entries.push(`"${n},,${bytes.length}"`);
        }
        return [used, VOLUME_BYTES - 16 * CLUSTER - used, ...entries].join(',');
    }

    /* The log the plate would have written: a line a second since the connect, as LOG? and LOG:ALL? give it. */
    function logLines() {
        const out = [];

        for (let s = 0; s <= Math.floor(plate.t - lead); s++) {
            out.push(`${(lead + s).toFixed(0)}s demo: ${plate.run} ${plate.temp.toFixed(1)}C\n`);
        }
        return out;
    }

    /* SETTings:<NAME> or SETTings:<NAME>? from its header: the entry of SETTINGS, or null. */
    const settingOf = (header) => SETTINGS.find((s) => headerMatches(
        `${HEADER.SETTING}:${s.name}${header.endsWith('?') ? '?' : ''}`, header)) ?? null;

    function setSetting(s, arg) {
        const v = s.bool ? bool(arg) : num(arg);

        if (arg === undefined || arg.trim() === '') {
            fail(ERR.MISSING_PARAMETER);
        } else if (v === null) {
            fail(ERR.ILLEGAL_VALUE);
        } else if (running()) {
            fail(ERR.REFUSED_NOW, RUN_GOING);
        } else if (!s.bool && (v < s.min || v > s.max)) {
            fail(ERR.OUT_OF_RANGE);
        } else if (!s.bool && Math.abs(v / s.step - Math.round(v / s.step)) > 1e-6) {
            fail(ERR.ILLEGAL_VALUE);
        } else {
            plate.config[s.key] = v;
        }
    }

    /* TEMPerature <C>: whole C from 50 to the module's limit. */
    function setTemp(args) {
        const c = num(args[0]);

        if (args.length === 0) {
            fail(ERR.MISSING_PARAMETER);
        } else if (c === null || c !== Math.round(c)) {
            fail(ERR.ILLEGAL_VALUE);
        } else if (c < MIN_C || c > maxC(plate.module)) {
            fail(ERR.OUT_OF_RANGE);
        } else {
            plate.manual = c;
        }
    }

    /* HEAT ON|OFF. */
    function heat(args) {
        const on = bool(args[0]);

        if (args.length === 0) {
            fail(ERR.MISSING_PARAMETER);
        } else if (on === null) {
            fail(ERR.ILLEGAL_VALUE);
        } else if (on === 0) {
            plate.stop();
        } else if (plate.run === RUN.PROG) {
            fail(ERR.REFUSED_NOW, RUN_GOING);
        } else if (plate.run !== RUN.HEAT && plate.block() !== '') {
            fail(ERR.REFUSED_START, plate.block());
        } else {
            plate.heatOn();
        }
    }

    /* PROGram:RUN "<file>". */
    function runProgram(args) {
        const file = unquote(args[0]);
        const found = file !== null && [...plate.files.keys()].find((n) => n.toLowerCase() === file.toLowerCase());

        if (file === null) {
            fail(args.length === 0 ? ERR.MISSING_PARAMETER : ERR.ILLEGAL_VALUE);
        } else if (running()) {
            fail(ERR.REFUSED_NOW, RUN_GOING);
        } else if (!found) {
            fail(ERR.FILE_NOT_FOUND);
        } else if (plate.block() !== '') {
            fail(ERR.REFUSED_START, plate.block());
        } else {
            const words = check(plate.files.get(found), {
                startDc: Math.round(plate.temp * 10), maxDc: maxDcOf(plate.module), collect: false,
            }).words;

            if (words !== '') {
                fail(ERR.REFUSED_START, words);
            } else {
                plate.runProgram(found);
            }
        }
    }

    /* SYSTem:KEY A|B[,<ms>]: a tap takes the end screen away; the rest of the buttons the fake does not model. */
    function key(args) {
        const ms = args[1] === undefined ? 100 : num(args[1]);

        if (args.length === 0) {
            fail(ERR.MISSING_PARAMETER);
        } else if (!/^[AB]$/i.test(args[0]) || ms === null) {
            fail(ERR.ILLEGAL_VALUE);
        } else if (ms < 30 || ms > 10000) {
            fail(ERR.OUT_OF_RANGE);
        } else if (plate.run === RUN.END) {
            plate.run = RUN.IDLE;
        }
    }

    /* One command: its header and the bytes after it. A query's answer as text or as the bytes of a block. */
    function dispatch(header, rest) {
        const args = parameters(new TextDecoder().decode(rest));
        const is = (h) => headerMatches(h, header);
        const s = settingOf(header);

        advance();
        if (is(HEADER.IDN)) {
            return 'OpenWare,MHP50,3B0F1A2C4D5E6F7081920A1B,1C2D3E4F';
        } else if (is(HEADER.ERROR)) {
            const e = errors.shift() ?? { code: 0, text: 'No error' };

            return `${e.code},"${e.text}"`;
        } else if (is(HEADER.KEY)) {
            key(args);
        } else if (is(HEADER.FAULT)) {
            return '';                  /* no fault recorded */
        } else if (is(HEADER.FAULT_CLEAR)) {
            /* nothing to forget */
        } else if (is(HEADER.LOG)) {
            const lines = logLines();
            const out = lines.slice(logSent).join('');

            logSent = lines.length;
            return block(new TextEncoder().encode(out));
        } else if (is(HEADER.LOG_ALL)) {
            return block(new TextEncoder().encode(logLines().join('')));
        } else if (is(HEADER.MEASURE)) {
            return measure();
        } else if (is(HEADER.TEMP_QUERY)) {
            return String(plate.manual);
        } else if (is(HEADER.TEMP)) {
            setTemp(args);
        } else if (is(HEADER.HEAT_QUERY)) {
            return running() ? 'ON' : 'OFF';
        } else if (is(HEADER.HEAT)) {
            heat(args);
        } else if (is(HEADER.RUN)) {
            runProgram(args);
        } else if (is(HEADER.SETTINGS)) {
            return SETTINGS.map((x) => `${x.name}=${settingValue(x)}`).join(',');
        } else if (s !== null && header.endsWith('?')) {
            return settingValue(s);
        } else if (s !== null) {
            setSetting(s, args[0]);
        } else if (is(HEADER.PD)) {
            return pd();
        } else if (is(HEADER.CATALOG)) {
            return catalog();
        } else if (is(HEADER.READ)) {
            const n = unquote(args[0]);

            if (n === null || !plate.files.has(n)) {
                fail(ERR.FILE_NOT_FOUND);
            } else {
                return block(plate.files.get(n));
            }
        } else if (is(HEADER.WRITE)) {
            write(rest);
        } else if (is(HEADER.DELETE)) {
            const n = unquote(args[0]);

            if (running()) {
                fail(ERR.REFUSED_NOW, RUN_GOING);
            } else if (n === null || !plate.files.delete(n)) {
                fail(ERR.FILE_NOT_FOUND);
            }
        } else if (is(HEADER.INIT)) {
            if (running()) {
                fail(ERR.REFUSED_NOW, RUN_GOING);
            } else {
                plate.files.clear();
            }
        } else if (is(HEADER.SPI)) {
            const len = num(args[1]);

            if (num(args[0]) === null || len === null || len < 0 || len > 65536) {
                fail(ERR.OUT_OF_RANGE);
            } else {
                return block(new Uint8Array(len).fill(0xFF));
            }
        } else {
            fail(ERR.UNDEFINED_HEADER);
        }
        return undefined;
    }

    /* MMEMory:DATA "<name>",#<d><length><bytes>. */
    function write(rest) {
        const head = new TextDecoder().decode(rest.subarray(0, Math.min(rest.length, 80)));
        const m = /^\s*"([^"]*)"\s*,\s*#(\d)/.exec(head);

        if (!m) {
            fail(ERR.BLOCK_DATA);
            return;
        }
        const at = head.indexOf('#');
        const d = Number(m[2]);
        const len = Number(head.slice(at + 2, at + 2 + d));
        const bytes = rest.slice(at + 2 + d, at + 2 + d + len);

        if (running()) {
            fail(ERR.REFUSED_NOW, RUN_GOING);
        } else if (m[1].length < 1 || m[1].length > 64) {
            fail(ERR.FILE_NAME);
        } else if (bytes.length !== len) {
            fail(ERR.BLOCK_DATA);
        } else if (len > MAX_FILE) {
            fail(ERR.OUT_OF_RANGE);
        } else {
            plate.files.set(m[1], bytes);
        }
    }

    /*
     * A whole line: its commands in their order; the answers of its queries go out as one line, separated by ';', a
     * query that failed with nothing in its place. A line of commands only answers nothing.
     */
    function executeLine(bytes) {
        const answers = [];

        for (const c of commands(bytes)) {
            let from = 0;

            while (from < c.length && (c[from] === 0x20 || c[from] === 0x09)) {
                from++;
            }
            const body = c.subarray(from);
            const space = body.findIndex((b) => b === 0x20 || b === 0x09);
            const header = new TextDecoder().decode(space < 0 ? body : body.subarray(0, space));

            if (header === '') {
                continue;
            }
            const a = dispatch(header, space < 0 ? new Uint8Array(0) : body.subarray(space + 1));

            if (header.endsWith('?')) {
                answers.push(typeof a === 'string' ? new TextEncoder().encode(a) : a ?? new Uint8Array(0));
            }
        }
        if (answers.length === 0) {
            return;
        }
        const size = answers.reduce((n, a) => n + a.length, 0) + answers.length;
        const out = new Uint8Array(size);
        let at = 0;

        answers.forEach((a, i) => {
            out.set(a, at);
            at += a.length;
            out[at++] = i === answers.length - 1 ? 0x0A : 0x3B;
        });
        reply(out);
    }

    /* The lines complete in the input, each up to its LF; a block's bytes are skipped over, whatever they hold. */
    function take() {
        for (;;) {
            let quoted = false;
            let end = -1;

            for (let i = 0; i < input.length; i++) {
                const b = input[i];

                if (b === 0x22) {
                    quoted = !quoted;
                } else if (b === 0x23 && !quoted) {
                    const e = blockEnd(input, i);

                    if (e < 0) {
                        return;
                    }
                    i = e;
                } else if (b === 0x0A && !quoted) {
                    end = i;
                    break;
                }
            }
            if (end < 0) {
                return;
            }
            const bytes = Uint8Array.from(input.slice(0, end > 0 && input[end - 1] === 0x0D ? end - 1 : end));

            input = input.slice(end + 1);
            executeLine(bytes);
        }
    }

    return {
        async connect() {
            if (plate === null) {
                throw new Error('demo: no plate in reach');
            }
            t0 ??= performance.now();
            return { services: [NUS_SERVICE], characteristics: [NUS_RX, NUS_TX] };
        },

        async send(uuid, bytes) {
            if (uuid === NUS_RX) {
                input.push(...bytes);
                take();
            }
        },

        async notify(uuid, cb) {
            if (uuid === NUS_TX) {
                notifyCb = cb;
            }
        },

        onDisconnect() {},

        disconnect() {},
    };
}
