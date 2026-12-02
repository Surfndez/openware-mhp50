/*
 * The MHP50 app: the main screen (home.js) and the pages over it, the settings (settings_page.js), the programs
 * (programs_page.js) and the editor of one program (editor_page.js), one link to the plate (link.js). A loop every
 * TICK_MS draws the page on show when the link's state has changed and keeps the screen on while the plate is linked;
 * MEASure? is polled on every page.
 */

import { createPages } from '../../../src/shell/pages.js';
import { keepAwake } from '../../../src/shell/wakelock.js';
import { createLink } from '../link.js';
import { editorPage } from './editor_page.js';
import { homePage } from './home.js';
import { programsPage } from './programs_page.js';
import { settingsPage } from './settings_page.js';

const TICK_MS = 100;

/*
 * Mounts the app into container over transport; demo: { screen, page } of ?demo, the page swiped to ('power') and the
 * page to open ('settings'). Returns the unmount.
 */
export function mountApp(container, transport, demo = {}) {
    const link = createLink(transport);
    const pages = createPages(container);
    const settings = settingsPage(link);
    /* a program opened from the programs page; a run started from it goes back to the main screen, which shows it */
    const programs = programsPage(link, (name, text, isNew) => pages.push(editorPage(link, name, text, {
        isNew,
        onSaved: (n, bytes) => programs.saved(n, bytes),
        onRan: () => pages.backTo(1),
    })));
    const home = homePage(link, { settings: () => pages.push(settings), programs: () => pages.push(programs) }, demo);
    let seq = -1;
    let shown = null;

    pages.push(home);
    if (demo.page === 'settings') {
        pages.push(settings);
    }
    link.start();
    /* every page polls: the editor plans from the plate's temperature, and every page sees a run start or end */
    link.setPolling(true);
    const timer = setInterval(() => {
        const page = pages.top();

        keepAwake(link.state.linked);
        if (page !== home) {
            link.setPdWanted(false);        /* the power page of the main screen asks for PD? again when it shows */
        }
        if (page !== shown) {
            /* a refusal belongs to the page it was shown on; the settings and the files are read again as their pages open */
            link.clearError();
            if (page === settings) {
                link.readConfig();
            } else if (page === programs) {
                link.readCatalog();
            }
        }
        if (page !== shown || link.state.seq !== seq) {
            shown = page;
            seq = link.state.seq;
            page.render();
        }
    }, TICK_MS);

    return () => {
        clearInterval(timer);
        link.stop();
        keepAwake(false);
        pages.destroy();
    };
}
