/* The MHP50 hot plate on our own firmware (openware-mhp50): its SCPI channel over the Nordic UART Service. */

import { createFakeTransport } from './fake.js';
import { NAME_PREFIX, NUS_SERVICE } from './protocol.js';
import { mountApp } from './ui/app.js';

const STYLE_URL = new URL('./style.css', import.meta.url).href;

let unmountApp = null;
let style = null;

/* The module's stylesheet, linked while it is mounted. */
function linkStyle() {
    style = document.createElement('link');
    style.rel = 'stylesheet';
    style.href = STYLE_URL;
    document.head.append(style);
}

export default {
    id: 'mhp50',
    name: 'MHP50 hot plate',
    /* the plate advertises the service and the name MHP50-XXXXXXXX */
    filters: [{ services: [NUS_SERVICE], namePrefix: NAME_PREFIX }],
    services: [NUS_SERVICE],
    optionalServices: [],

    mount(container, transport) {
        linkStyle();
        unmountApp = mountApp(container, transport);
    },

    unmount() {
        unmountApp?.();
        unmountApp = null;
        style?.remove();
        style = null;
    },

    /* the states the screen before a link offers (fake.js STATES, nolink left out) */
    demos: { idle: 'Idle', heat: 'Heating', prog: 'Program', end: 'Done' },

    /* ?demo=<state> (fake.js), with &screen=graph|power for the swiped page and &page=settings for the settings. */
    demo(container, params) {
        const transport = createFakeTransport(params.get('demo'));

        if (transport === null) {
            return false;
        }
        linkStyle();
        unmountApp = mountApp(container, transport, {
            screen: params.get('screen'),
            page: params.get('page'),
        });
        return true;
    },
};
