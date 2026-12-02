/*
 * The plate's settings as a phone list (fw/app/settings.c, docs/UI.md 5 «Настройки»), the four presets of manual
 * heating with them: SETTings? when the page opens, and each change written at once with its SETTings:<NAME> command,
 * in the range and the step of protocol.js SETTINGS. What the plate refused stands over the list in its words, and the
 * list shows what the plate holds again.
 */

import { SETTINGS } from '../protocol.js';
import { h } from './dom.js';

/* A setting's value as the list shows it. */
function shown(s, v) {
    if (s.key === 'pdW' && v === 0) {
        return 'Contract';          /* 0: the whole power of the contract */
    }
    if (s.decimals) {
        return `${v > 0 ? '+' : ''}${v.toFixed(s.decimals)}°C`;
    }
    return s.unit === 'C' ? `${v}°C` : s.unit ? `${v} ${s.unit}` : String(v);
}

/* The row of setting s: the label, then off and on, or the value between minus and plus. */
function settingRow(link, s) {
    const ls = link.state;
    const label = h('span', { className: 'label', textContent: s.label });

    if (s.bool) {
        const buttons = ['Off', 'On'].map((name, i) => h('button', {
            textContent: name,
            onclick: () => link.setSetting(s.key, i),
        }));

        return {
            element: h('li', {}, label, h('span', { className: 'seg' }, ...buttons)),
            render() {
                const v = ls.config?.[s.key];

                buttons.forEach((b, i) => {
                    b.setAttribute('aria-pressed', String(v === i));
                    b.disabled = !ls.linked || v === undefined;
                });
            },
        };
    }
    const value = h('span', { className: 'value' });
    const step = (dir) => {
        const v = ls.config?.[s.key];

        if (v !== undefined) {
            const next = Math.round((v + dir * s.step) / s.step) * s.step;

            link.setSetting(s.key, Math.min(s.max, Math.max(s.min, Number(next.toFixed(1)))));
        }
    };
    const minus = h('button', { className: 'small', textContent: '−', onclick: () => step(-1) });
    const plus = h('button', { className: 'small', textContent: '+', onclick: () => step(1) });

    return {
        element: h('li', {}, label, minus, value, plus),
        render() {
            const v = ls.config?.[s.key];
            const off = !ls.linked || v === undefined;

            value.textContent = v === undefined ? '—' : shown(s, v);
            minus.disabled = off || v <= s.min;
            plus.disabled = off || v >= s.max;
        },
    };
}

export function settingsPage(link) {
    const notice = h('p', { className: 'notice' });
    const rows = SETTINGS.map((s) => settingRow(link, s));
    const list = h('ul', { className: 'list' });

    SETTINGS.forEach((s, i) => {
        if (s.key === 'preset1') {
            list.append(h('li', { className: 'head', textContent: 'Presets of manual heating' }));
        }
        list.append(rows[i].element);
    });
    return {
        title: 'Settings',
        element: h('div', { className: 'settings-page' }, notice, list),
        render() {
            rows.forEach((r) => r.render());
            notice.textContent = link.state.linked ? link.state.error : 'No link';
        },
    };
}
