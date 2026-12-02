/*
 * The program editor, after the one of the Ukuetis kiln controller: two views of one program, the step cards and the
 * G-code text, an edit in either shown at once in the other, over the plan chart, which is drawn again at every change,
 * and the banner of what keeps the plate from running it, each problem with its line (program.js holds the program,
 * gcode.js checks it as the plate does). Every command the plate runs is a card, a sentence with its fields in it;
 * the name, the tolerance and the settles are the fields of the program at the top. Save writes the file
 * (MMEMory:DATA, then SYSTem:ERRor?), Run starts it (PROGram:RUN), saving it first when it has changes; what the plate
 * refuses stands over them in its own words. Export downloads the program as a .gcode file to the phone. Leaving with
 * changes not saved asks first.
 */

import { MAX_STEPS, MAX_TEXT, KIND, maxDcOf } from '../gcode.js';
import {
    CARD_KINDS, RATE_UNITS, TIME_UNITS, analyse, bytesOf, cardOf, codeOf, commentOf, createProgram, dropField, fieldsOf,
    insertAfter, isCard, moveCard, newCard, numberText, rateUnitFor, removeLine, setCode, setField, setText, textOf,
    typedNumber,
} from '../program.js';
import { writeLine } from '../protocol.js';
import { h } from './dom.js';
import { PLAN_H, drawPlan } from './plan_chart.js';
import { W, el } from './svg.js';

const KIND_WORDS = { ramp: 'Ramp', hold: 'Hold', wait: 'Wait to cool', fan: 'Fan', led: 'LED', beep: 'Beep' };
const START_DC = 250;                   /* the plan starts at 25 C without a plate to read */

/* 0.1 C as "245" or "245.5". */
const deg = (dc) => String(Math.round(dc) / 10);

/* ms as "45 s", "6 min 5 s", "1 h 3 min". */
export function durationText(ms) {
    const s = Math.round(ms / 1000);

    if (s < 60) {
        return `${s} s`;
    }
    if (s < 3600) {
        return `${Math.floor(s / 60)} min${s % 60 ? ` ${s % 60} s` : ''}`;
    }
    const m = Math.round(s / 60);

    return `${Math.floor(m / 60)} h${m % 60 ? ` ${m % 60} min` : ''}`;
}

/* A number input as wide as its size in digits, or as what it holds when that is longer (245.5, 28.33). */
function fitWidth(input) {
    const n = Math.max(Number(input.dataset.size), input.value.length);

    input.style.width = `calc(${n}ch + 12px)`;      /* digits, 4 px padding a side, the border, 2 px for the caret */
}

/* An input for a number: the phone's keypad of digits and a point. */
function numberInput(value, size, oninput) {
    const input = h('input', {
        className: 'num', type: 'text', value, inputMode: 'decimal', enterKeyHint: 'done', autocomplete: 'off',
        spellcheck: false,
    });

    input.dataset.size = String(size);
    fitWidth(input);
    input.addEventListener('input', () => fitWidth(input));
    input.addEventListener('input', oninput);
    input.addEventListener('keydown', (e) => {
        if (e.key === 'Enter') {
            input.blur();
        }
    });
    return input;
}

/* A word that changes to the next of its values at a tap. */
function toggle(word, onclick) {
    return h('button', { className: 'toggle', type: 'button', textContent: word, onclick });
}

const words = (s) => h('span', { className: 'words', textContent: s });

/*
 * The page of file name with text in it; isNew when the file is not on the plate yet. onSaved(name, bytes) after a
 * save, onRan() after a run that started.
 */
export function editorPage(link, name, text, { isNew = false, onSaved = () => {}, onRan = () => {} } = {}) {
    const ls = link.state;
    const prog = createProgram(text);
    let savedText = isNew ? null : textOf(prog);
    let view = 'cards';
    let a = null;                       /* the last analyse() */
    let picker = null;                  /* the card whose list of new steps is open ('end' for the one at the end) */
    let busy = '';                      /* 'save' or 'run' while one goes */
    let notice = '';
    let noticeOk = false;
    let tolUnit = fieldsOf(prog).tolUnit;
    let shownStart = null;
    let shownMax = null;
    const rateUnits = new Map();        /* line id -> the rate unit its card shows */
    const timeUnits = new Map();        /* line id -> the time unit last picked on its card, shown while its time is empty */
    const cards = new Map();            /* line id -> { el, text, update(entry) } */
    const kept = new Map();             /* line id -> the element of a line kept as written */

    const dirty = () => savedText === null || textOf(prog) !== savedText;
    const linked = () => ls.linked && ls.st !== null;
    const startDc = () => (linked() && ls.st.temp !== null ? Math.round(ls.st.temp * 10) : START_DC);
    const maxDc = () => maxDcOf(linked() ? ls.st.module : null);
    const typing = (node) => document.activeElement?.tagName === 'INPUT' && node.contains(document.activeElement);

    /* ---- the parts of the page ---- */

    const banner = h('div', { className: 'banner' });
    const chart = el('svg', { class: 'panel', viewBox: `0 0 ${W} ${PLAN_H}`, role: 'img', 'aria-label': 'Plan' });
    const summary = h('p', { className: 'summary' });
    const nameInput = h('input', { className: 'text', type: 'text', enterKeyHint: 'done', autocomplete: 'off',
        placeholder: name });
    const nameNote = h('p', { className: 'field-note' });
    const tolInput = numberInput('', 4, () => editField('tol', tolInput.value));
    const tolToggle = toggle('°C', () => {
        tolUnit = tolUnit === 'C' ? '%' : 'C';
        if (tolInput.value.trim() !== '') {
            setField(prog, 'tol', tolInput.value, tolUnit);
        }
        refresh();
    });
    const rampInput = numberInput('', 4, () => editField('settleRamp', rampInput.value));
    const holdInput = numberInput('', 4, () => editField('settleHold', holdInput.value));
    const fieldsNote = h('p', { className: 'field-note' });
    const fieldErrors = h('div', { className: 'field-errors' });
    const tabs = h('div', { className: 'seg tabs' },
        ...['Steps', 'Text'].map((label, i) => h('button', {
            textContent: label,
            onclick: () => {
                view = i === 0 ? 'cards' : 'text';
                picker = null;
                refresh();
            },
        })));
    const cardList = h('div', { className: 'cards' });
    const addButton = h('button', { className: 'add', type: 'button', textContent: '+ Add a step',
        onclick: () => {
            picker = picker === 'end' ? null : 'end';
            refresh();
        } });
    const endPicker = h('div', { className: 'picker' });
    const gutter = h('div', { className: 'gutter', ariaHidden: 'true' });
    const area = h('textarea', { className: 'code', wrap: 'off', spellcheck: false, autocapitalize: 'off',
        autocomplete: 'off' });
    const textView = h('div', { className: 'text-view' }, gutter, area);
    const noticeLine = h('p', { className: 'notice' });
    const saveButton = h('button', { className: 'save', type: 'button', onclick: () => save() });
    const runButton = h('button', { className: 'run', type: 'button', onclick: () => run() });

    nameInput.addEventListener('input', () => editField('name', nameInput.value));
    /* a field left empty when the owner is done with it: its line goes, and the plate's default holds; 'blur' and not
       'change', which does not come when the field ends as empty as it began */
    for (const [key, input] of [['name', nameInput], ['tol', tolInput], ['settleRamp', rampInput],
        ['settleHold', holdInput]]) {
        input.addEventListener('blur', () => {
            if (input.value.trim() === '') {
                dropField(prog, key);
                refresh();
            }
        });
    }
    area.addEventListener('input', () => {
        setText(prog, area.value);
        refresh();
    });

    function editField(key, value) {
        setField(prog, key, value, tolUnit);
        refresh();
    }

    /* ---- the cards ---- */

    /* The list of new steps to insert after the line of id (null: at the end of the program). */
    function fillPicker(box, id) {
        box.replaceChildren(...CARD_KINDS.map((kind) => h('button', {
            type: 'button', textContent: KIND_WORDS[kind],
            onclick: () => {
                const after = id === null ? null : a.lines.find((l) => l.id === id);
                const before = after ?? [...a.lines].reverse().find((l) => l.to !== null);
                const to = before?.to ?? null;
                const newId = insertAfter(prog, id, newCard(kind, to === null ? null : Math.round(to / 10), maxDc() / 10));

                picker = null;
                refresh();
                cards.get(newId)?.el.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
            },
        })), h('button', { type: 'button', className: 'cancel', textContent: '✕', ariaLabel: 'Close',
            onclick: () => {
                picker = null;
                refresh();
            } }));
    }

    /*
     * The card of a line: one row of its line number, the sentence with its fields and the buttons (up, down,
     * insert, delete), as the kiln editor of Ukuetis lays a step out; under it what the plan makes of the line, its
     * comment, and its problems. update(entry) refreshes all but the fields.
     */
    function buildCard(entry) {
        const id = entry.id;
        const c = cardOf(entry.text);
        const lineNo = h('span', { className: 'line-no' });
        const up = h('button', { className: 'icon', type: 'button', textContent: '↑', ariaLabel: 'Up',
            onclick: () => {
                moveCard(prog, id, -1);
                refresh();
            } });
        const down = h('button', { className: 'icon', type: 'button', textContent: '↓', ariaLabel: 'Down',
            onclick: () => {
                moveCard(prog, id, 1);
                refresh();
            } });
        const add = h('button', { className: 'icon', type: 'button', textContent: '+', ariaLabel: 'Insert after',
            onclick: () => {
                picker = picker === id ? null : id;
                refresh();
            } });
        const del = h('button', { className: 'icon del', type: 'button', textContent: '✕', ariaLabel: 'Delete',
            onclick: () => {
                removeLine(prog, id);
                cards.delete(id);
                refresh();
            } });
        const sentence = h('div', { className: 'sentence' });
        const hint = h('p', { className: 'hint' });
        const comment = h('p', { className: 'comment' });
        const errors = h('p', { className: 'errors' });
        const box = h('div', { className: 'picker' });
        const card = h('div', { className: `card ${c.kind}` },
            h('div', { className: 'card-row' },
                lineNo, sentence, h('div', { className: 'controls' }, up, down, add, del)),
            hint, comment, errors, box);
        let current = entry;
        let valueInput = null;          /* the time of a ramp or a hold, or the rate of a ramp */
        let rateUnit = null;
        /* an empty time writes no unit letter into the line, so the unit picked before typing it is kept here */
        const timeUnit = c.value === '' ? timeUnits.get(id) ?? c.unit : c.unit;
        let rgb = null;
        const sInput = numberInput(c.s ?? '', 3, () => write({}));
        /* the card's fields as they stand, typed or not */
        const values = () => {
            const v = { s: sInput.value };

            if (c.kind === 'ramp' && c.mode === 'rate') {
                Object.assign(v, { rate: valueInput.value, rateUnit });
            } else if (valueInput !== null) {
                Object.assign(v, { value: valueInput.value, unit: timeUnit });
            }
            if (rgb !== null) {
                Object.assign(v, { r: rgb[0].value, g: rgb[1].value, b: rgb[2].value });
            }
            return v;
        };
        /* the card's line written again from its fields, with these changed */
        const write = (changed) => {
            setCode(prog, id, codeOf({ ...c, ...values(), ...changed }));
            refresh();
        };

        switch (c.kind) {
        case 'ramp': {
            const mode = toggle({ time: 'in', rate: 'at', once: 'at once' }[c.mode], () => {
                const from = current.from ?? startDc();
                const target = typedNumber(sInput.value);
                const delta = target === null ? 0 : Math.abs(target * 10 - from) / 10;

                if (c.mode === 'time') {
                    /*
                     * the same ramp at a rate, in the largest unit where it is 1 or more, else per hour: in hundredths
                     * of such a unit the ramp's length moves by 0.5 % at most
                     */
                    const seconds = (typedNumber(valueInput.value) ?? 0) * timeUnit.seconds;
                    const perHour = seconds > 0 ? delta / seconds * 3600 : 0;
                    const unit = RATE_UNITS.find((u) => perHour / u.per >= 1) ?? RATE_UNITS[2];
                    const v = perHour > 0 ? Math.round(perHour / unit.per * 100) / 100 : 1;

                    rateUnits.set(id, unit);
                    write({ mode: 'rate', rate: numberText(v), rateUnit: unit });
                } else if (c.mode === 'rate') {
                    write({ mode: 'once' });
                } else {
                    write({ mode: 'time', unit: TIME_UNITS[0], value: '60' });
                }
            });

            sentence.append(words('Ramp to'), sInput, words('°C'), mode);
            if (c.mode === 'time') {
                valueInput = numberInput(c.value, 3, () => write({}));
                sentence.append(valueInput, timeToggle());
            } else if (c.mode === 'rate') {
                rateUnit = rateUnits.get(id) ?? rateUnitFor(c.rate);
                valueInput = numberInput(numberText(c.rate / rateUnit.per), 3, () => write({}));
                sentence.append(valueInput, toggle(rateUnit.word, () => {
                    /* the rate stays, the card shows it in the next unit */
                    rateUnits.set(id, RATE_UNITS[(RATE_UNITS.indexOf(rateUnit) + 1) % RATE_UNITS.length]);
                    cards.delete(id);
                    refresh();
                }));
            }
            break;
        }
        case 'hold':
            valueInput = numberInput(c.value, 3, () => write({}));
            sentence.append(words('Hold'), sInput, words('°C for'), valueInput, timeToggle());
            break;
        case 'wait':
            sentence.append(words('Wait until the plate cools to'), sInput, words('°C'));
            break;
        case 'fan':
            sentence.append(words('Fan at'), sInput, words('%'));
            break;
        case 'led': {
            const swatch = h('input', { className: 'swatch', type: 'color', ariaLabel: 'Colour' });
            const hex = () => `#${rgb.map((i) => Math.max(0, Math.min(255, Math.round(typedNumber(i.value) ?? 0)))
                .toString(16).padStart(2, '0')).join('')}`;

            rgb = [c.r, c.g, c.b].map((v) => numberInput(v, 3, () => {
                swatch.value = hex();
                write({});
            }));
            swatch.value = hex();
            swatch.addEventListener('input', () => {
                [1, 3, 5].forEach((k, i) => {
                    rgb[i].value = String(parseInt(swatch.value.slice(k, k + 2), 16));
                    fitWidth(rgb[i]);
                });
                write({});
            });
            sentence.append(words('LED'), swatch, words('R'), rgb[0], words('G'), rgb[1], words('B'), rgb[2]);
            break;
        }
        default:
            sentence.append(words('Beep'));
            break;
        }

        /*
         * The time unit of a ramp or a hold, s, min, h: the number stays and takes the next unit, as the tolerance's
         * unit does, so the owner types the time and then picks its unit, and a round of taps comes back to the same
         * time (and to the same line, when it is written as the card writes it).
         */
        function timeToggle() {
            return toggle(timeUnit.word, () => {
                const next = TIME_UNITS[(TIME_UNITS.indexOf(timeUnit) + 1) % TIME_UNITS.length];

                timeUnits.set(id, next);
                if (valueInput.value.trim() === '') {
                    cards.delete(id);       /* the line stays as it is: the card is drawn anew to show the unit */
                    refresh();
                } else {
                    write({ unit: next });
                }
            });
        }

        return {
            el: card,
            kind: c.kind,
            text: entry.text,
            update(e, first, last) {
                current = e;
                lineNo.textContent = String(e.line);
                up.disabled = first;
                down.disabled = last;
                hint.textContent = hintOf(e, cardOf(e.text));
                comment.textContent = commentOf(e.text);
                errors.textContent = e.problems.map((p) => p.reason).join('; ');
                card.classList.toggle('bad', e.problems.length !== 0);
                add.setAttribute('aria-expanded', String(picker === id));
                box.hidden = picker !== id;
                if (picker === id && box.childElementCount === 0) {
                    fillPicker(box, id);
                } else if (picker !== id) {
                    box.replaceChildren();
                }
            },
        };
    }

    /* What the plan makes of a card's line, in a few words. */
    function hintOf(e, c) {
        const target = typedNumber(c.s ?? '');
        const from = e.from;

        if (e.problems.some((p) => p.parse)) {
            return '';
        }
        switch (c.kind) {
        case 'ramp': {
            if (from === null || target === null) {
                return '';
            }
            const dir = target * 10 >= from ? 'heats' : 'cools';

            if (c.mode === 'once') {
                return `${dir} from ${deg(from)} °C at once`;
            }
            const rate = e.ms > 0 ? Math.abs(target * 10 - from) / 10 / (e.ms / 1000) : 0;
            const rateWords = rate >= 0.1 ? `${Math.round(rate * 10) / 10} °C/s` : `${Math.round(rate * 600) / 10} °C/min`;

            return c.mode === 'time' ? `${dir} from ${deg(from)} °C, ${rateWords}`
                : `${dir} from ${deg(from)} °C, ${durationText(e.ms)}`;
        }
        case 'hold':
            if (from !== null && target !== null && Math.abs(target * 10 - from) >= 1) {
                return `jumps from ${deg(from)} °C first`;
            }
            return typedNumber(c.value ?? '') ? '' : 'no time given: a jump only';
        case 'wait':
            return 'the heater is off until then';
        case 'fan':
            return typedNumber(c.s ?? '') === 0 ? 'the module’s own fan curve' : 'never below the module’s own fan curve';
        default:
            return '';
        }
    }

    function renderCards() {
        const want = [];
        const entries = a.lines.filter((l) => isCard(l.kind));

        for (const e of a.lines) {
            if (isCard(e.kind)) {
                let c = cards.get(e.id);

                if (!c || c.kind !== e.kind || (c.text !== e.text && !typing(c.el))) {
                    c = buildCard(e);
                    cards.set(e.id, c);
                }
                c.text = e.text;
                c.update(e, e === entries[0], e === entries.at(-1));
                want.push(c.el);
            } else if (e.kind === null && e.text.trim() !== '') {
                let k = kept.get(e.id);

                if (!k || k.dataset.text !== e.text) {
                    k = h('p', { className: 'kept', textContent: e.text, title: `Line ${e.line}, kept as written` });
                    k.dataset.text = e.text;
                    kept.set(e.id, k);
                }
                want.push(k);
            }
        }
        want.push(addButton, endPicker);
        want.forEach((node, i) => {
            if (cardList.children[i] !== node) {
                cardList.insertBefore(node, cardList.children[i] ?? null);
            }
        });
        while (cardList.children.length > want.length) {
            cardList.lastChild.remove();
        }
        const ids = new Set(a.lines.map((l) => l.id));

        for (const id of [...cards.keys(), ...kept.keys()]) {
            if (!ids.has(id)) {
                cards.delete(id);
                kept.delete(id);
            }
        }
        endPicker.hidden = picker !== 'end';
        if (picker === 'end' && endPicker.childElementCount === 0) {
            fillPicker(endPicker, null);
        } else if (picker !== 'end') {
            endPicker.replaceChildren();
        }
    }

    /* ---- the rest ---- */

    /* The plate's own words in the title, every problem under it in the order of the lines. */
    function renderBanner() {
        const problems = [...a.problems].sort((x, y) => x.line - y.line);

        banner.hidden = problems.length === 0;
        if (problems.length === 0) {
            banner.replaceChildren();
            return;
        }
        const where = (line) => (line === 0 ? 'the whole file' : `line ${line}`);
        const detail = problems.length === 1 ? `The problem is on ${where(problems[0].line)}.`
            : `${problems.length} problems, the first on ${where(problems[0].line)}.`;

        banner.replaceChildren(
            h('p', { className: 'banner-title', textContent: `The plate will not run this: “${a.words}”` }),
            h('p', { className: 'banner-detail', textContent: detail }),
            h('ul', {}, ...problems.map((p) => h('li', {
                textContent: `${p.line === 0 ? 'File' : `Line ${p.line}`}: ${p.reason}`,
            }))));
    }

    function renderFields() {
        const f = fieldsOf(prog);
        const set = (input, v) => {
            if (document.activeElement !== input) {
                input.value = v;
                if (input.dataset.size) {
                    fitWidth(input);
                }
            }
        };

        set(nameInput, f.name);
        set(tolInput, f.tol);
        set(rampInput, f.settleRamp);
        set(holdInput, f.settleHold);
        if (f.tol !== '') {
            tolUnit = f.tolUnit;
        }
        tolToggle.textContent = tolUnit === '%' ? '%' : '°C';
        tolInput.placeholder = tolUnit === '%' ? '1' : '2';
        nameNote.textContent = f.name !== f.nameKept ? `The plate keeps the first 31 bytes: “${f.nameKept}”` : '';
        const p = a.parsed.profile;
        const tol = p.tolPct ? `${p.tol / 10} % of the target` : `±${p.tol / 10} °C`;

        fieldsNote.textContent = `A ramp ends after ${p.settleRamp / 1000} s within ${tol} of its target; a hold starts `
            + `counting after ${p.settleHold / 1000} s within it.`;
        const bad = a.lines.filter((l) => l.kind !== null && !isCard(l.kind) && l.problems.length !== 0);

        fieldErrors.replaceChildren(...bad.map((l) => h('p', {
            textContent: `Line ${l.line}: ${l.problems.map((x) => x.reason).join('; ')}`,
        })));
    }

    function renderSummary() {
        const plan = a.plan;
        const steps = a.parsed.profile.steps;
        const waits = steps.filter((s) => s.kind === KIND.WAIT).length;
        const parts = [`Planned ${durationText(plan.totalMs)} from ${deg(plan.points[0].v)} °C`
            + `${linked() && ls.st.temp !== null ? ' (the plate now)' : ''}`];

        if (plan.peak > 0) {
            parts.push(`peak ${deg(plan.peak)} °C`);
        }
        if (waits > 0) {
            parts.push(`${waits} ${waits === 1 ? 'wait' : 'waits'} to cool`);
        }
        parts.push(`${steps.length} of ${MAX_STEPS} steps`);
        if (a.bytes > MAX_TEXT * 0.8) {
            parts.push(`${a.bytes} of ${MAX_TEXT} bytes`);
        }
        summary.textContent = `${parts.join(', ')}.`;
    }

    function renderText() {
        const lines = a.lines;
        const bad = new Set(a.problems.map((p) => p.line));

        if (document.activeElement !== area) {
            area.value = textOf(prog);
        }
        area.rows = Math.max(lines.length, 4);
        if (gutter.childElementCount !== lines.length || [...gutter.children].some((g, i) => g.classList.contains('bad') !== bad.has(i + 1))) {
            gutter.replaceChildren(...lines.map((l) => h('span', { className: bad.has(l.line) ? 'bad' : '',
                textContent: String(l.line) })));
        }
    }

    function renderActions() {
        const on = linked();

        saveButton.textContent = busy === 'save' ? 'Saving…' : 'Save';
        saveButton.disabled = !on || busy !== '' || !dirty();
        runButton.textContent = busy === 'run' ? 'Starting…' : dirty() ? 'Save and run' : 'Run';
        runButton.disabled = !on || busy !== '';
        noticeLine.textContent = on ? notice : 'No link';
        noticeLine.classList.toggle('ok', on && noticeOk);
    }

    /* Everything again from the program as it stands; the field being typed into keeps what is typed. */
    function refresh() {
        shownStart = startDc();
        shownMax = maxDc();
        a = analyse(prog, shownStart, shownMax);
        tabs.children[0].setAttribute('aria-pressed', String(view === 'cards'));
        tabs.children[1].setAttribute('aria-pressed', String(view === 'text'));
        cardList.hidden = view !== 'cards';
        textView.hidden = view !== 'text';
        drawPlan(chart, a, Math.min(shownMax, a.plan.hi));
        renderBanner();
        renderSummary();
        renderFields();
        renderCards();
        renderText();
        if (notice !== '' && noticeOk && dirty()) {
            notice = '';
        }
        renderActions();
    }

    /* ---- save and run ---- */

    async function save() {
        const bytes = bytesOf(prog);
        const text0 = textOf(prog);

        if (bytes.length > MAX_TEXT) {
            notice = `The plate takes files of at most ${MAX_TEXT} bytes; this one has ${bytes.length}.`;
            noticeOk = false;
            renderActions();
            return false;
        }
        busy = 'save';
        notice = '';
        renderActions();
        try {
            await link.command(writeLine(name, bytes));
            savedText = text0;
            notice = `Saved to the plate as ${name}.`;
            noticeOk = true;
            onSaved(name, bytes);
            link.readCatalog();
            return true;
        } catch (e) {
            notice = e.message;
            noticeOk = false;
            return false;
        } finally {
            busy = '';
            renderActions();
        }
    }

    async function run() {
        if (dirty() && !(await save())) {
            return;
        }
        busy = 'run';
        notice = '';
        renderActions();
        const refused = await link.run(name);

        busy = '';
        if (refused === '') {
            onRan();
            return;
        }
        notice = refused;
        noticeOk = false;
        renderActions();
    }

    /* The program as the editor has it, changes not saved included, as a file in the phone's downloads. */
    function exportFile() {
        /* octet-stream: with text/plain a browser may add .txt to the name */
        const url = URL.createObjectURL(new Blob([bytesOf(prog)], { type: 'application/octet-stream' }));

        h('a', { href: url, download: name }).click();
        /* the download takes the blob after the click returns, iOS only after its "Download?" is answered */
        setTimeout(() => URL.revokeObjectURL(url), 40000);
    }

    /* Closing or reloading the page with changes not saved: the browser asks. */
    const onUnload = (e) => {
        if (dirty()) {
            e.preventDefault();
            e.returnValue = '';
        }
    };

    window.addEventListener('beforeunload', onUnload);
    refresh();

    return {
        title: name,
        action: h('button', { textContent: 'Export', onclick: exportFile }),
        element: h('div', { className: 'editor' },
            banner,
            chart,
            summary,
            h('div', { className: 'fields' },
                h('label', { className: 'field wide' }, h('span', { textContent: 'Name' }), nameInput),
                nameNote,
                h('div', { className: 'field-row' },
                    h('label', { className: 'field' }, h('span', { textContent: 'Tolerance' }), tolInput, tolToggle),
                    h('label', { className: 'field' }, h('span', { textContent: 'Ramp settle' }), rampInput, words('s')),
                    h('label', { className: 'field' }, h('span', { textContent: 'Hold settle' }), holdInput, words('s'))),
                fieldsNote,
                fieldErrors),
            tabs,
            cardList,
            textView,
            h('div', { className: 'actions' }, noticeLine, h('div', { className: 'buttons' }, saveButton, runButton))),

        /* The link's state changed: the plan again if the plate's temperature or module moved it, the buttons. */
        render() {
            if (startDc() !== shownStart || maxDc() !== shownMax) {
                refresh();
            } else {
                renderActions();
            }
        },

        /* The page may go: no changes, or the owner lets them go. */
        leave() {
            if (dirty() && !window.confirm(`Leave without saving? The changes to ${name} will be lost.`)) {
                return false;
            }
            window.removeEventListener('beforeunload', onUnload);
            return true;
        },
    };
}
