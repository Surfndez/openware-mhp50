/* A horizontal swipe on an element (give it touch-action: pan-y): cb(+1) for one to the left, cb(-1) to the right. */

const SWIPE_PX = 50;

export function onSwipe(el, cb) {
    let id = null;
    let x0 = 0;
    let y0 = 0;

    el.addEventListener('pointerdown', (e) => {
        id = e.pointerId;
        x0 = e.clientX;
        y0 = e.clientY;
    });
    el.addEventListener('pointerup', (e) => {
        if (e.pointerId !== id) {
            return;
        }
        id = null;
        const dx = e.clientX - x0;
        const dy = e.clientY - y0;

        if (Math.abs(dx) >= SWIPE_PX && Math.abs(dx) > 2 * Math.abs(dy)) {
            cb(dx < 0 ? 1 : -1);
        }
    });
    el.addEventListener('pointercancel', () => {
        id = null;
    });
}
