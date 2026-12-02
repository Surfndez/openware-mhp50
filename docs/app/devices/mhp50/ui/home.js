/*
 * The main screen: the header with what the plate's glass says (status.js); under it the graph and the power pages,
 * swiped (graph.js, power.js); the line of what keeps the link from coming up; and the controls. Manual: minus and
 * plus by 5 C and the four presets of SETTings? write the plate's manual setpoint (TEMPerature) at once, which moves
 * the heating going and is where Start (HEAT ON) heats to otherwise. Program: the .gcode files of the plate's disk,
 * one picked to start. Start becomes Stop (HEAT OFF) while a run goes, and shows the plate's words instead of starting
 * when MEASure? says why heating would not start; what the plate refused stands under it, in its own words. The tab
 * follows a run that starts. The header opens the programs page and the settings.
 */

import { onSwipe } from '../../../src/shell/swipe.js';
import { MANUAL_STEP_C, MIN_C, PRESET_KEYS, RUN, maxC, programFiles } from '../protocol.js';
import { h } from './dom.js';
import { GRAPH_H, drawGraph } from './graph.js';
import { POWER_H, drawPower } from './power.js';
import { createRunPlan } from './run_plan.js';
import { STATUS_H, drawStatus } from './status.js';
import { W, el } from './svg.js';

const SCREENS = [
    { name: 'Graph', height: GRAPH_H, draw: drawGraph },
    { name: 'Power', height: POWER_H, draw: drawPower },
];

function clamp(v, lo, hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

/* Two or more choices side by side; pick(i) takes one, render(on) marks the one in force. */
function segmented(names, pick) {
    const buttons = names.map((name, i) => h('button', { textContent: name, onclick: () => pick(i) }));

    return {
        element: h('div', { className: 'seg tabs' }, ...buttons),
        render(on) {
            buttons.forEach((b, i) => b.setAttribute('aria-pressed', String(i === on)));
        },
    };
}

/*
 * The main screen over link; open.settings() shows the settings, open.programs() the programs; demo.screen 'power'
 * opens on the power page.
 */
export function homePage(link, open, demo = {}) {
    const ls = link.state;
    const runPlan = createRunPlan(link);
    const status = el('svg', { class: 'panel', viewBox: `0 0 ${W} ${STATUS_H}`, role: 'img', 'aria-label': 'Plate' });
    const panel = el('svg', { class: 'panel', role: 'img' });
    const dots = SCREENS.map(() => h('span', { className: 'dot' }));
    const name = h('span', { className: 'name' });
    const problem = h('p', { className: 'problem' });
    const sp = h('span', { className: 'sp-value' });
    const start = h('button', { className: 'start' });
    const notice = h('p', { className: 'notice' });
    const fileList = h('ul', { className: 'files' });
    let screen = demo.screen === 'power' ? 1 : 0;
    let mode = 'manual';
    let manualC = null;         /* the setpoint written here and not yet read back from TEMPerature? */
    let picked = null;          /* the file picked here */
    let lastRun = null;
    let filesKey = '';
    let page = null;

    const render = () => page.render();
    const linked = () => ls.linked && ls.st !== null;
    const going = () => linked() && (ls.st.run === RUN.HEAT || ls.st.run === RUN.PROG);
    const shownC = () => manualC ?? ls.st?.manual ?? null;
    const files = () => (ls.catalog ? programFiles(ls.catalog.files) : []);

    /* The file Start runs: the one going, else the one picked, else the first. */
    function fileToRun() {
        const list = files();

        if (ls.st?.run === RUN.PROG && ls.st.file) {
            return ls.st.file;
        }
        return list.some((f) => f.name === picked) ? picked : list[0]?.name ?? null;
    }

    /*
     * The setpoint of manual heating, written to the plate at once: the heating going moves to it, otherwise Start
     * heats to it. Shown until the plate gives it back, or until it refuses it.
     */
    function setManual(c) {
        const v = clamp(c, MIN_C, maxC(ls.st?.module));

        manualC = v;
        link.setTemp(v).then((words) => {
            if (words !== '' && manualC === v) {
                manualC = null;
                render();
            }
        });
        render();
    }

    const tabs = segmented(['Manual', 'Program'], (i) => {
        mode = i === 0 ? 'manual' : 'program';
        if (mode === 'program') {
            link.readCatalog();
        }
        render();
    });
    const minus = h('button', { className: 'step', textContent: '−', onclick: () => setManual(shownC() - MANUAL_STEP_C) });
    const plus = h('button', { className: 'step', textContent: '+', onclick: () => setManual(shownC() + MANUAL_STEP_C) });
    const presets = PRESET_KEYS.map((key) => h('button', {
        className: 'preset',
        onclick: () => {
            if (ls.config) {
                setManual(ls.config[key]);
            }
        },
    }));
    const manualBox = h('div', { className: 'manual' },
        h('div', { className: 'setpoint' },
            minus,
            h('div', { className: 'sp' }, h('span', { className: 'sp-label', textContent: 'Heat to' }), sp),
            plus),
        h('div', { className: 'presets' }, ...presets));
    const programBox = h('div', { className: 'program' }, fileList);

    /* A second tap before the plate has answered the first would start or stop twice, and the second answer would say
     * "A run is going" under a run that went fine. */
    let acting = false;

    start.onclick = async () => {
        if (acting) {
            return;
        }
        acting = true;
        render();
        if (going()) {
            await link.heatOff();
        } else if (mode === 'manual') {
            await link.heatOn();
        } else if (fileToRun() !== null) {
            await link.run(fileToRun());
        }
        acting = false;
        render();
    };
    onSwipe(panel, (dir) => {
        screen = clamp(screen + dir, 0, SCREENS.length - 1);
        render();
    });

    /* The files, built again only when the list or the pick changes. */
    function renderFiles() {
        const list = files();
        const chosen = fileToRun();
        const lock = ls.st?.run === RUN.PROG;
        const empty = !linked() ? 'waiting for the plate'
            : ls.catalogError || (ls.catalog === null ? 'reading the disk…'
                : list.length === 0 ? 'No .gcode files on the plate’s disk' : '');
        const key = JSON.stringify([empty, list.map((f) => f.name), chosen, lock]);

        if (key === filesKey) {
            return;
        }
        filesKey = key;
        if (empty) {
            fileList.replaceChildren(h('li', { className: 'empty', textContent: empty }));
            return;
        }
        fileList.replaceChildren(...list.map((f) => h('li', {},
            h('button', {
                className: f.name === chosen ? 'file on' : 'file',
                textContent: f.name,
                disabled: lock && f.name !== chosen,
                onclick: () => {
                    picked = f.name;
                    render();
                },
            }))));
    }

    page = {
        title: 'MHP50',
        action: h('div', { className: 'actions-head' },
            h('button', { className: 'programs', textContent: 'Programs', onclick: open.programs }),
            h('button', { className: 'settings', textContent: 'Settings', onclick: open.settings })),
        element: h('div', { className: 'home' },
            status,
            h('div', { className: 'swiped' }, panel),
            problem,
            h('div', { className: 'screens' }, ...dots, name),
            tabs.element,
            manualBox,
            programBox,
            start,
            notice),
        render() {
            const st = ls.st;
            const on = linked();
            const prog = on && st.run === RUN.PROG;
            const s = SCREENS[screen];

            if (on && st.run !== lastRun) {
                mode = st.run === RUN.HEAT ? 'manual' : st.run === RUN.PROG ? 'program' : mode;
                lastRun = st.run;
            }
            if (manualC !== null && on && st.manual === manualC) {
                manualC = null;
            }
            drawStatus(status, ls);
            panel.setAttribute('viewBox', `0 0 ${W} ${s.height}`);
            panel.setAttribute('aria-label', s.name);
            s.draw(panel, ls, performance.now(), runPlan.update(performance.now()));
            link.setPdWanted(screen === 1);
            problem.textContent = ls.linked ? ls.problem
                : [ls.problem, ls.step && `${ls.step}…`].filter(Boolean).join(' · ');
            dots.forEach((d, i) => d.classList.toggle('on', i === screen));
            name.textContent = s.name;
            tabs.render(mode === 'manual' ? 0 : 1);
            manualBox.hidden = mode !== 'manual';
            programBox.hidden = mode !== 'program';
            /* manual heating: the setpoint is not moved while a program goes */
            minus.disabled = !on || prog || shownC() === null;
            plus.disabled = !on || prog || shownC() === null;
            sp.textContent = on && shownC() !== null ? `${shownC()}°C` : '—';
            presets.forEach((b, i) => {
                const v = ls.config?.[PRESET_KEYS[i]];

                b.textContent = v === undefined ? '—' : `${v}°`;
                b.disabled = !on || prog || v === undefined;
                b.classList.toggle('on', v === shownC());
            });
            renderFiles();
            /* Start, Stop, or why the plate would not start */
            const block = on && !going() ? st.block : '';

            start.textContent = going() ? 'STOP' : block || 'START';
            start.classList.toggle('on', going());
            start.classList.toggle('blocked', block !== '');
            start.disabled = !on || block !== '' || (!going() && mode === 'program' && fileToRun() === null);
            notice.textContent = ls.error;
        },
    };
    return page;
}
