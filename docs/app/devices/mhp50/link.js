/*
 * The link to the plate: a client of its SCPI channel (protocol.js, fw/app/scpi.h) over an abstract transport, one
 * exchange at a time. At every link it turns on the notifications of the plate's output, reads *IDN?, empties the
 * error queue and reads MEASure? with TEMPerature? in one line, which makes it linked; then SETTings?,
 * MMEMory:CATalog? and PD?. While polling is on (every page has it on) it reads "MEAS?;TEMP?" again 0.5 s after
 * each read ends, with ";PD?" added every 2 s while the power page shows. A query waits for its line or block answer;
 * a command is followed by SYSTem:ERRor?, and an error it got is thrown as a PlateError with the words the owner
 * reads. An action of the owner is its command line, then "SYST:ERR?;MEAS?;TEMP?" in one line, so the screen shows
 * its result at once. After a disconnect it connects again by itself.
 *
 * The transport (shell/webble.js, fake.js):
 *   connect()         resolves to { services, characteristics }, the UUIDs found; at once with the same while connected
 *   send(uuid, u8a)   writes in pieces, each again while the plate's input has no room for it; resolves once the
 *                     plate has taken the last
 *   notify(uuid, cb)  turns notifications on; cb(u8a) for each value notified in this connection
 *   onDisconnect(cb)  cb() at every disconnect
 *   disconnect()
 *
 * No DOM, no navigator.
 */

import {
    NUS_RX, NUS_TX, cmd, errorWords, number, parseCatalog, parseError, parseIdn, parseMeasure, parsePd, parseSettings,
    SETTINGS, splitAnswers,
} from './protocol.js';

const POLL_MS = 500;            /* the poll is read again 0.5 s after a read ends, while polling is on */
const PD_PERIOD_MS = 2000;      /* PD? with a poll, this long after its last read, while the power page shows */
const POLL_LINE = cmd.join(cmd.measure(), cmd.tempQuery());     /* what the plate is doing and its manual setpoint */
const ANSWER_MS = 5000;         /* an answer that has sent nothing for this long is not coming */
const RECONNECT_MS = 1000;      /* a connect or a first pass that failed is tried again this long after */
const ERROR_QUEUE = 8;          /* the entries of a pipe's error queue (scpi.h) */

const LF = 0x0A;
const CR = 0x0D;
const HASH = 0x23;
const encoder = new TextEncoder();
const decoder = new TextDecoder();

/* An error the plate put into its queue for a command: code and text as it gave them, the message what the owner reads. */
export class PlateError extends Error {
    constructor(e) {
        super(errorWords(e));
        this.code = e.code;
        this.text = e.text;
    }
}

/* The bytes the plate sent that no answer has taken yet, kept as the pieces they came in. */
function createInbox() {
    let pieces = [];
    let head = 0;               /* bytes of pieces[0] already taken */
    let size = 0;

    return {
        get size() {
            return size;
        },

        push(bytes) {
            if (bytes.length !== 0) {
                pieces.push(bytes);
                size += bytes.length;
            }
        },

        clear() {
            pieces = [];
            head = 0;
            size = 0;
        },

        at(i) {
            let k = 0;

            i += head;
            while (i >= pieces[k].length) {
                i -= pieces[k].length;
                k++;
            }
            return pieces[k][i];
        },

        /* The place of the first byte b, -1 if there is none. */
        indexOf(b) {
            let base = -head;

            for (const p of pieces) {
                const i = p.indexOf(b, base < 0 ? -base : 0);

                if (i >= 0) {
                    return base + i;
                }
                base += p.length;
            }
            return -1;
        },

        /* The first n bytes, taken out. */
        take(n) {
            const out = new Uint8Array(n);
            let got = 0;

            while (got < n) {
                const p = pieces[0];
                const k = Math.min(p.length - head, n - got);

                out.set(p.subarray(head, head + k), got);
                got += k;
                head += k;
                if (head === p.length) {
                    pieces.shift();
                    head = 0;
                }
            }
            size -= n;
            return out;
        },
    };
}

/*
 * A whole answer out of the inbox: a block #<d><length><bytes> and LF as its bytes, a line up to LF as text (a CR
 * before the LF dropped); undefined while the answer is not all there.
 */
function takeAnswer(box) {
    const n = box.size;

    if (n === 0) {
        return undefined;
    }
    if (box.at(0) === HASH) {
        if (n < 2) {
            return undefined;
        }
        const d = box.at(1) - 0x30;

        if (d >= 1 && d <= 9) {
            if (n < 2 + d) {
                return undefined;
            }
            let len = 0;

            for (let i = 0; i < d; i++) {
                len = len * 10 + (box.at(2 + i) - 0x30);
            }
            const end = 2 + d + len;

            if (n < end + 1) {
                return undefined;
            }
            const cr = box.at(end) === CR ? 1 : 0;

            if (n < end + cr + 1) {
                return undefined;
            }
            box.take(2 + d);
            const data = box.take(len);

            box.take(cr + 1);
            return data;
        }
    }
    const lf = box.indexOf(LF);

    if (lf < 0) {
        return undefined;
    }
    const bytes = box.take(lf + 1);

    return decoder.decode(bytes.subarray(0, lf > 0 && bytes[lf - 1] === CR ? lf - 1 : lf));
}

/* The transport as above. */
export function createLink(transport) {
    /* What the user interface reads. */
    const state = {
        /* the link holds and MEASure? has been read at least once in it; false from the disconnect */
        linked: false,
        /* counts up with every change below */
        seq: 0,
        /* *IDN? of this link: { maker, model, uid, build } */
        idn: null,
        /*
         * the last MEASure? (the app's names of protocol.js MEASURE) and manual, the manual setpoint TEMPerature?
         * gave with it (null when that failed); kept over a disconnect
         */
        st: null,
        /* the last SETTings? (keys of protocol.js SETTINGS), with the app's own writes in it at once */
        config: null,
        /* the last PD?: { mv, ma, pdos } */
        pd: null,
        /* the last MMEMory:CATalog?: { used, free, files }, null when it could not be read; catalogError then says why */
        catalog: null,
        catalogError: '',
        /*
         * Every MEASure? since the link first came up, { t (performance.now() ms), temp, setpoint, power, available };
         * a disconnect adds { t, gap: true }, where the lines break.
         */
        history: [],
        /*
         * While not linked, what the screen shows under the panel: the last failure ('disconnected', 'step: error')
         * and the step under way ('connect', 'identity', ...); both '' once linked. While linked, problem is the
         * failure of the last poll, '' once a poll answers.
         */
        problem: '',
        step: '',
        /* What the last action of the owner could not do, in the words he reads; '' when it went through or none came yet. */
        error: '',
    };

    const box = createInbox();
    let gen = 0;                /* counts the links: an exchange of an older one fails */
    let jobGen = 0;             /* the link the job running now belongs to */
    let connected = false;      /* the transport is connected and the plate's output notifies */
    let stopped = false;
    let waiter = null;          /* { resolve, reject, timer } of the answer awaited */
    const queue = [];           /* { key, fn, resolve, reject, promise } */
    let running = false;
    let polling = false;
    let pdWanted = false;
    let pollTimer = null;
    let pdAt = -Infinity;       /* when PD? was last read */

    const now = () => performance.now();
    const changed = () => {
        state.seq++;
    };
    const why = (e) => e?.message || e?.name || String(e);

    /* While not linked: the step under way and the last failure the screen shows. */
    function note(step, problem) {
        if (!state.linked && (state.step !== step || state.problem !== problem)) {
            state.step = step;
            state.problem = problem;
            changed();
        }
    }

    /* ---- one exchange at a time ---- */

    function onBytes(bytes) {
        box.push(bytes);
        if (waiter !== null) {
            arm();
            deliver();
        }
    }

    function deliver() {
        const a = takeAnswer(box);

        if (a !== undefined && waiter !== null) {
            const w = waiter;

            waiter = null;
            clearTimeout(w.timer);
            w.resolve(a);
        }
    }

    /* The answer's clock starts again with every byte that comes. */
    function arm() {
        const w = waiter;

        clearTimeout(w.timer);
        w.timer = setTimeout(() => {
            if (waiter === w) {
                waiter = null;
                w.reject(new Error('no answer'));
            }
        }, ANSWER_MS);
    }

    function answer() {
        return new Promise((resolve, reject) => {
            waiter = { resolve, reject, timer: null };
            arm();
            deliver();
        });
    }

    /* Sends a line (text without its LF, or the bytes of a whole line with it); bytes no answer took are dropped first. */
    async function send(line) {
        if (!connected || jobGen !== gen) {
            throw new Error('not linked');
        }
        box.clear();
        await transport.send(NUS_RX, typeof line === 'string' ? encoder.encode(`${line}\n`) : line);
    }

    /* The oldest entry of the error queue. */
    async function readError() {
        await send(cmd.error());
        const line = await answer();
        const e = parseError(line);

        if (e === null) {
            throw new Error(`error queue: ${line}`);
        }
        return e;
    }

    /* After a failed query: the error the plate queued for it, else failure, thrown. */
    async function throwQueued(failure) {
        let queued = null;

        try {
            queued = await readError();
        } catch {
            /* that has no answer either: the first failure stands */
        }
        throw queued !== null && queued.code !== 0 ? new PlateError(queued) : failure;
    }

    /*
     * A query's answer, a line as text or a block as bytes. A query that fails answers nothing in its place and puts
     * its error into the queue, which tells why; so does a query that got no answer at all.
     */
    async function queryNow(line) {
        let failure = null;

        await send(line);
        try {
            const a = await answer();

            if (a !== '') {
                return a;
            }
            failure = new Error('empty answer');
        } catch (e) {
            failure = e;
        }
        return throwQueued(failure);
    }

    /*
     * The answers of a line of n queries, none of them a block, in their order. One that failed answers nothing in its
     * place: then the error queue tells why, as for queryNow().
     */
    async function queriesNow(line, n) {
        let failure = null;

        await send(line);
        try {
            const a = await answer();
            const parts = typeof a === 'string' ? splitAnswers(a) : [];

            if (parts.length === n && parts.every((p) => p !== '')) {
                return parts;
            }
            failure = new Error(`${parts.filter((p) => p !== '').length} of ${n} answers`);
        } catch (e) {
            failure = e;
        }
        return throwQueued(failure);
    }

    /* A command, then the error queue: an error there is what the command could not do. */
    async function commandNow(line) {
        await send(line);
        const e = await readError();

        if (e.code !== 0) {
            throw new PlateError(e);
        }
    }

    /*
     * Runs fn() after the jobs before it, to its end before the next; a job with a key replaces the one of that key
     * still waiting, and both callers get its result.
     */
    function enqueue(fn, key = null) {
        if (key !== null) {
            const waiting = queue.find((j) => j.key === key);

            if (waiting) {
                waiting.fn = fn;
                return waiting.promise;
            }
        }
        const job = { key, fn };

        job.promise = new Promise((resolve, reject) => {
            job.resolve = resolve;
            job.reject = reject;
        });
        queue.push(job);
        pump();
        return job.promise;
    }

    async function pump() {
        if (running || !connected || queue.length === 0) {
            return;
        }
        const job = queue.shift();

        running = true;
        jobGen = gen;
        try {
            job.resolve(await job.fn());
        } catch (e) {
            job.reject(e);
        }
        running = false;
        pump();
    }

    /* ---- what the link reads ---- */

    /* The answers of MEASure? and TEMPerature? taken into the state; the first poll that does it makes the link. */
    function takeState(measure, temp) {
        const st = parseMeasure(measure);

        if (st === null) {
            throw new Error(`MEASure?: ${measure.length} bytes, a value missing`);
        }
        st.manual = number(temp);
        state.st = st;
        state.history.push({ t: now(), temp: st.temp, setpoint: st.setpoint, power: st.power, available: st.available });
        if (!state.linked) {
            state.linked = true;
            state.step = '';
        }
        state.problem = '';
        changed();
    }

    function takePd(answer) {
        const pd = parsePd(answer);

        if (pd !== null) {
            state.pd = pd;
            changed();
        }
    }

    /* "MEAS?;TEMP?", with ";PD?" when it is wanted and due. */
    async function readState() {
        const pd = pdWanted && now() - pdAt >= PD_PERIOD_MS;
        const parts = await queriesNow(pd ? cmd.join(POLL_LINE, cmd.pd()) : POLL_LINE, pd ? 3 : 2);

        takeState(parts[0], parts[1]);
        if (pd) {
            pdAt = now();
            takePd(parts[2]);
        }
    }

    async function readConfig() {
        const line = await queryNow(cmd.settings());
        const config = parseSettings(line);

        if (config === null) {
            throw new Error(`SETTings?: ${line}`);
        }
        state.config = config;
        changed();
    }

    async function readCatalog() {
        try {
            const line = await queryNow(cmd.catalog());

            state.catalog = parseCatalog(line);
            state.catalogError = state.catalog === null ? `catalog: ${line}` : '';
        } catch (e) {
            state.catalog = null;
            state.catalogError = why(e);
        }
        changed();
    }

    async function readPd() {
        pdAt = now();
        takePd(await queryNow(cmd.pd()));
    }

    /* ---- the link's own sequence ---- */

    function schedulePoll(ms) {
        clearTimeout(pollTimer);
        pollTimer = null;
        if (polling && connected && state.linked) {
            pollTimer = setTimeout(poll, ms);
        }
    }

    function poll() {
        pollTimer = null;
        enqueue(readState, 'poll').catch((e) => {
            if (state.linked) {
                state.problem = `state: ${why(e)}`;
                changed();
            }
        }).finally(() => schedulePoll(POLL_MS));
    }

    /* The first pass of a link: who it is, an empty error queue, the state; then the rest of what the screens show. */
    function firstPass(g) {
        enqueue(async () => {
            note('identity', state.problem);
            const idn = parseIdn(await queryNow(cmd.idn()));

            if (idn === null) {
                throw new Error('not an identity');
            }
            state.idn = idn;
            note('error queue', state.problem);
            for (let i = 0; i <= ERROR_QUEUE && (await readError()).code !== 0; i++) {
                /* an error left from before this link belongs to nobody */
            }
            note('state', state.problem);
            await readState();
        }).then(() => {
            enqueue(readConfig).catch(() => {});
            enqueue(readCatalog, 'catalog');
            enqueue(readPd).catch(() => {});
            schedulePoll(0);
        }, (e) => {
            if (g === gen) {
                note('', `${state.step}: ${why(e)}`);
                setTimeout(() => {
                    if (g === gen && !stopped) {
                        firstPass(g);
                    }
                }, RECONNECT_MS);
            }
        });
    }

    async function connect() {
        const g = gen;
        let found;

        note('connect', state.problem);
        try {
            found = await transport.connect();
            if (g !== gen || stopped) {
                return;
            }
            if (!found.characteristics.includes(NUS_RX) || !found.characteristics.includes(NUS_TX)) {
                throw new Error(`${found.services.length} services, ${found.characteristics.length} characteristics, `
                    + `no UART (first: ${found.characteristics[0] ?? 'none'})`);
            }
            note('notifications', state.problem);
            await transport.notify(NUS_TX, (bytes) => {
                if (g === gen) {
                    onBytes(bytes);
                }
            });
        } catch (e) {
            if (g === gen && !stopped) {
                note('', `${state.step}: ${why(e)}`);
                setTimeout(connect, RECONNECT_MS);
            }
            return;
        }
        if (g !== gen || stopped) {
            return;
        }
        connected = true;
        firstPass(g);
    }

    transport.onDisconnect(() => {
        gen++;
        connected = false;
        clearTimeout(pollTimer);
        pollTimer = null;
        if (waiter !== null) {
            const w = waiter;

            waiter = null;
            clearTimeout(w.timer);
            w.reject(new Error('disconnected'));
        }
        for (const job of queue.splice(0)) {
            job.reject(new Error('disconnected'));
        }
        box.clear();
        if (state.linked) {
            state.history.push({ t: now(), gap: true });
        }
        state.linked = false;
        state.problem = 'disconnected';
        state.step = '';
        changed();
        if (!stopped) {
            connect();
        }
    });

    /*
     * An action of the owner: the command line, then "SYST:ERR?;MEAS?;TEMP?" in one line, so the screen shows the
     * result at once; what the command could not do becomes state.error. key: a newer action of the same key replaces
     * one still waiting; wordsOf: what an error says to the owner. Resolves to the error's words, '' when it went through.
     */
    function act(line, key = null, wordsOf = errorWords) {
        state.error = '';
        changed();
        return enqueue(async () => {
            let words = '';

            try {
                await send(line);
                await send(cmd.join(cmd.error(), POLL_LINE));
                const a = await answer();
                const parts = typeof a === 'string' ? splitAnswers(a) : [];
                const e = parseError(parts[0] ?? '');

                words = e === null ? 'no answer from the error queue' : e.code !== 0 ? wordsOf(e) : '';
                if (parts.length === 3 && parts[1] !== '' && parts[2] !== '') {
                    takeState(parts[1], parts[2]);
                }
            } catch (e) {
                words ||= why(e);
            }
            state.error = words;
            changed();
            return words;
        }, key).catch((e) => why(e));
    }

    return {
        state,

        start() {
            connect();
        },

        /* Ends the link for good: no reconnect. */
        stop() {
            stopped = true;
            clearTimeout(pollTimer);
            transport.disconnect();
        },

        /* "MEAS?;TEMP?" every 0.5 s (on) or not. */
        setPolling(on) {
            if (on === polling) {
                return;
            }
            polling = on;
            if (on) {
                schedulePoll(0);
            } else {
                clearTimeout(pollTimer);
                pollTimer = null;
            }
        },

        /* PD? with the polls (on) or not; the power page reads it while it shows. */
        setPdWanted(on) {
            pdWanted = on;
        },

        /* Forgets state.error: the screen it was shown on is gone. */
        clearError() {
            if (state.error !== '') {
                state.error = '';
                changed();
            }
        },

        /*
         * Sets the setpoint of manual heating to c (TEMPerature): what HEAT ON starts at, and the manual heating going
         * moves to it.
         */
        setTemp(c) {
            return act(cmd.temp(c), 'temp');
        },

        /* Starts manual heating at the setpoint (HEAT ON). */
        heatOn() {
            return act(cmd.heatOn());
        },

        /* Stops the run going, manual or a program (HEAT OFF). */
        heatOff() {
            return act(cmd.heatOff());
        },

        /* Starts the program in this file of the plate's disk; the plate lists only the first 16 .gcode files. */
        run(file) {
            return act(cmd.run(file), null, (e) => (e.code === -256
                ? 'The plate does not find this program among the first 16 files of its disk' : errorWords(e)));
        },

        /*
         * Writes setting key (protocol.js SETTINGS) as v: the app shows v at once; when the plate refuses it, its error
         * becomes state.error and SETTings? is read again, to show what the plate holds.
         */
        setSetting(key, v) {
            const s = SETTINGS.find((x) => x.key === key);

            if (state.config !== null) {
                state.config[key] = v;
            }
            state.error = '';
            changed();
            return enqueue(async () => {
                try {
                    await commandNow(cmd.setting(s, v));
                } catch (e) {
                    state.error = why(e);
                    changed();
                    await readConfig().catch(() => {});
                }
            }, `setting ${key}`).catch(() => {});
        },

        /* Reads SETTings? again. */
        readConfig() {
            return enqueue(readConfig, 'config').catch(() => {});
        },

        /* Reads MMEMory:CATalog? again. */
        readCatalog() {
            return enqueue(readCatalog, 'catalog').catch(() => {});
        },

        /*
         * A query after the exchanges before it: resolves to its line (text) or block (Uint8Array); rejects with a
         * PlateError when the plate gave an error for it, with an Error when the link failed.
         */
        query(line) {
            return enqueue(() => queryNow(line));
        },

        /* A command (text without its LF, or the bytes of a whole line) and SYSTem:ERRor? after it; rejects as query(). */
        command(line) {
            return enqueue(() => commandNow(line));
        },
    };
}
