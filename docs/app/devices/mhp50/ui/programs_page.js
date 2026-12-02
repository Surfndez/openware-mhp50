/*
 * The programs page: the .gcode files of the plate's disk (MMEMory:CATalog?, without the ._ files a Mac leaves), each
 * with the name its P001 gives and the time it plans, or the words the plate would refuse it with; those come from
 * reading every file once (MMEMory:DATA?), one after the other, after the list shows. A file opens in the editor;
 * New starts one from a short program, Import writes a file from the phone to the disk, Copy writes a file again under
 * another name, Delete takes it off the disk after asking. What the plate refuses (during a run, in the disk mode)
 * stands over the list in its own words.
 */

import { MAX_TEXT, check, maxDcOf } from '../gcode.js';
import { PlateError } from '../link.js';
import { cmd, programFiles, writeLine } from '../protocol.js';
import { h } from './dom.js';
import { durationText } from './editor_page.js';

const MAX_NAME_BYTES = 64;              /* MMEMory:DATA takes 1..64 bytes of name */

/* The program New starts from. */
const TEMPLATE = `P001 New program
P150 D3
M150 R255 G80 B0    ; amber: warming up
K203 S150 C90       ; up to 150 C in 90 s
K107 S150 C60       ; hold it a minute
M150 R0 G0 B255     ; blue: the heater is off
K150                ; done
`;

const encoder = new TextEncoder();
const decoder = new TextDecoder();

/*
 * The file name the owner typed, as the disk takes it: ".gcode" added when it is not there; { error } when the plate
 * could not take it (a character FAT does not allow, a name the Mac's hidden files have, too long).
 */
export function fileName(typed) {
    let n = typed.trim();

    if (n === '') {
        return { error: 'A file needs a name.' };
    }
    if (!/\.gcode$/i.test(n)) {
        n += '.gcode';
    }
    if (/[^\x20-\x7E]/.test(n)) {
        return { error: 'The plate takes file names in Latin letters, digits and punctuation only.' };
    }
    if (/["*/:<>?\\|]/.test(n)) {
        return { error: 'A file name cannot hold " * / : < > ? \\ |.' };
    }
    if (n.startsWith('._') || n === '.gcode') {
        return { error: 'The plate leaves out files whose names start with ._ or have nothing before .gcode.' };
    }
    if (encoder.encode(n).length > MAX_NAME_BYTES) {
        return { error: `A file name takes at most ${MAX_NAME_BYTES} bytes.` };
    }
    return { name: n };
}

/* The programs page over link; open(name, text, isNew) shows a program in the editor. */
export function programsPage(link, open) {
    const ls = link.state;
    const notice = h('p', { className: 'notice' });
    const list = h('ul', { className: 'list programs' });
    const disk = h('p', { className: 'disk' });
    /* without accept Chrome on Android offers the camera too and asks for its permission; a phone keeps a .gcode file
       as application/octet-stream, a type it has no name for */
    const picker = h('input', {
        type: 'file', accept: '.gcode,application/octet-stream', hidden: true, onchange: () => importFile(),
    });
    const importButton = h('button', { textContent: 'Import', onclick: () => picker.click() });
    const cache = new Map();            /* name -> { size, text, words, title, ms } of the file as last read */
    let reading = false;
    let words = '';
    let wordsOk = false;
    let page = null;

    const files = () => (ls.catalog ? programFiles(ls.catalog.files) : []);
    const exists = (name) => (ls.catalog?.files ?? []).some((f) => f.name.toLowerCase() === name.toLowerCase());
    /* A line over the list: what the plate refused, or what was done (ok). */
    const say = (s, ok = false) => {
        words = s;
        wordsOk = ok;
        page.render();
    };

    /* What the list shows of a file: its P001 name, the time it plans, the plate's words when it would refuse it. */
    function remember(name, bytes) {
        const st = ls.st;
        const r = check(bytes, {
            startDc: ls.linked && st?.temp != null ? Math.round(st.temp * 10) : 250,
            maxDc: maxDcOf(ls.linked ? st?.module : null), collect: false,
        });

        cache.set(name, {
            size: bytes.length, text: decoder.decode(bytes), words: r.words, title: r.parsed.profile.name,
            ms: r.plan.totalMs,
        });
    }

    /* The files not read yet, one after the other. */
    async function readNext() {
        if (reading || !ls.linked) {
            return;
        }
        const next = files().find((f) => cache.get(f.name)?.size !== f.size);

        if (!next) {
            return;
        }
        reading = true;
        try {
            remember(next.name, await bytesOf(next.name));
        } catch (e) {
            /* the plate's refusal is the file's; a link that failed is tried again on the next pass */
            if (e instanceof PlateError) {
                cache.set(next.name, { size: next.size, text: null, words: e.message, title: '', ms: 0 });
            }
        }
        reading = false;
        page.render();
    }

    /* The file's bytes as the plate keeps them. */
    async function bytesOf(name) {
        const bytes = await link.query(cmd.read(name));

        return typeof bytes === 'string' ? encoder.encode(bytes) : bytes;
    }

    /* The text of a file: read again, it is short. */
    async function textOf(name) {
        remember(name, await bytesOf(name));
        return cache.get(name).text;
    }

    async function openFile(name) {
        try {
            say('');
            open(name, await textOf(name), false);
        } catch (e) {
            say(e.message);
        }
    }

    function newFile() {
        const typed = window.prompt('Name of the new program file', 'program.gcode');

        if (typed === null) {
            return;
        }
        const n = fileName(typed);

        if (n.error) {
            say(n.error);
        } else if (!exists(n.name) || window.confirm(`${n.name} is on the plate already. Start it over?`)) {
            say('');
            open(n.name, TEMPLATE, true);
        }
    }

    /* Asks for a file name (question, suggested) and writes what get() gives under it; done(name) is the line after. */
    async function writeAs(question, suggested, get, done) {
        const typed = window.prompt(question, suggested);

        if (typed === null) {
            return;
        }
        const n = fileName(typed);

        if (n.error) {
            say(n.error);
            return;
        }
        if (exists(n.name) && !window.confirm(`${n.name} is on the plate already. Replace it?`)) {
            return;
        }
        /* the link went while the picker or a question was up: a command now would wait and go out on the next link */
        if (!ls.linked) {
            say('No link');
            return;
        }
        try {
            const bytes = await get();

            await link.command(writeLine(n.name, bytes));
            remember(n.name, bytes);
            say(done(n.name), true);
        } catch (e) {
            say(e.message);
        }
        link.readCatalog();
    }

    function copyFile(name) {
        writeAs(`Copy ${name} as`, name.replace(/\.gcode$/i, ' copy.gcode'), () => bytesOf(name),
            (n) => `Copied to ${n}.`);
    }

    /* A file the phone picked, written to the plate's disk as it is. */
    function importFile() {
        const file = picker.files[0];

        picker.value = '';              /* the same file picked again fires change again */
        if (!file) {
            return;
        }
        if (file.size > MAX_TEXT) {
            say(`The plate takes files of at most ${MAX_TEXT} bytes; ${file.name} has ${file.size}.`);
            return;
        }
        writeAs(`Import ${file.name} as`, file.name, async () => new Uint8Array(await file.arrayBuffer()),
            (n) => `Imported as ${n}.`);
    }

    async function deleteFile(name) {
        if (!window.confirm(`Delete ${name} from the plate’s disk?`)) {
            return;
        }
        try {
            await link.command(cmd.delete(name));
            cache.delete(name);
            say(`Deleted ${name}.`, true);
        } catch (e) {
            say(e.message);
        }
        link.readCatalog();
    }

    let shownKey = '';

    page = {
        title: 'Programs',
        action: h('div', { className: 'actions-head' },
            importButton, h('button', { textContent: 'New', onclick: newFile })),
        element: h('div', { className: 'programs-page' }, notice, list, disk, picker),

        /* A file the editor saved: the list knows its text without reading it. */
        saved(name, bytes) {
            remember(name, bytes);
        },

        render() {
            const list0 = files();
            const empty = !ls.linked ? 'No link'
                : ls.catalogError || (ls.catalog === null ? 'Reading the disk…'
                    : list0.length === 0 ? 'No .gcode files on the plate’s disk' : '');
            const key = JSON.stringify([empty, list0.map((f) => [f.name, f.size, cache.get(f.name)])]);

            notice.textContent = words;
            notice.classList.toggle('ok', wordsOk);
            importButton.disabled = !ls.linked;
            disk.textContent = ls.catalog && ls.linked
                ? `${Math.round(ls.catalog.free / 1024)} KiB free on the plate’s disk` : '';
            if (key !== shownKey) {
                shownKey = key;
                if (empty) {
                    list.replaceChildren(h('li', { className: 'empty', textContent: empty }));
                } else {
                    list.replaceChildren(...list0.map((f) => {
                        const c = cache.get(f.name);
                        const sub = c === undefined || c.size !== f.size ? `${f.name} · reading…`
                            : c.words ? `${f.name} · ${c.words}` : `${f.name} · ${durationText(c.ms)}`;

                        return h('li', { className: 'program' },
                            h('button', { className: 'open', type: 'button', onclick: () => openFile(f.name) },
                                h('span', { className: 'title', textContent: c?.title || f.name }),
                                h('span', { className: c?.words ? 'sub bad' : 'sub', textContent: sub })),
                            h('button', { className: 'small', type: 'button', textContent: 'Edit',
                                onclick: () => openFile(f.name) }),
                            h('button', { className: 'small', type: 'button', textContent: 'Copy',
                                onclick: () => copyFile(f.name) }),
                            h('button', { className: 'small', type: 'button', textContent: 'Delete',
                                onclick: () => deleteFile(f.name) }));
                    }));
                }
            }
            readNext();
        },
    };
    return page;
}
