/*
 * The screen wake lock a device module holds while its device is linked: the browser lets it go whenever the page is
 * hidden, so it is taken again when the page shows. Without navigator.wakeLock nothing happens.
 */

let wanted = false;
let sentinel = null;

async function take() {
    if (!('wakeLock' in navigator) || sentinel !== null || document.visibilityState !== 'visible') {
        return;
    }
    try {
        const s = await navigator.wakeLock.request('screen');

        if (!wanted) {
            s.release();
            return;
        }
        sentinel = s;
        s.addEventListener('release', () => {
            sentinel = null;
        });
    } catch {
        /* refused (no permission, battery saver): the screen may go off */
    }
}

document.addEventListener('visibilitychange', () => {
    if (wanted) {
        take();
    }
});

/* Holds the screen on (on) or lets it go. */
export function keepAwake(on) {
    if (on === wanted) {
        return;
    }
    wanted = on;
    if (on) {
        take();
    } else if (sentinel !== null) {
        sentinel.release();
        sentinel = null;
    }
}
