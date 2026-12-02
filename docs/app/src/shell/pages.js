/*
 * The page frame of a device module: a header (back, the title, the page's own action) over one page at a time, the
 * pages a stack. A page is { title, element, action?: Element, render?(), leave?() }; render() is called when it shows;
 * leave() is asked before the page goes back, and a false keeps it (an editor with changes not saved). Every page
 * above the first has a history entry holding its depth, so the phone's back gesture goes back a page instead of
 * leaving the app and its link, and a jump back over several pages lands on the right one.
 */

export function createPages(container) {
    const stack = [];
    const back = document.createElement('button');
    const title = document.createElement('h1');
    const action = document.createElement('div');
    const header = document.createElement('header');
    const main = document.createElement('main');

    back.className = 'back';
    back.textContent = '‹';
    back.setAttribute('aria-label', 'Back');
    back.addEventListener('click', () => history.back());
    action.className = 'action';
    header.append(back, title, action);
    container.replaceChildren(header, main);

    function show() {
        const page = stack.at(-1);

        back.hidden = stack.length < 2;
        title.textContent = page.title;
        action.replaceChildren(...(page.action ? [page.action] : []));
        main.replaceChildren(page.element);
        page.render?.();
    }

    /*
     * The browser went back to the entry of a page lower in the stack; the page on top may say no, and stays. It goes
     * forward again to its own entry, which is still there, rather than pushing a new one: Chrome on Android skips the
     * whole app on the next back gesture once the app has added an entry the user did not tap for.
     */
    function onPop(e) {
        const depth = Math.max(1, e.state?.page ?? 1);

        if (stack.length <= depth) {
            return;
        }
        if (stack.at(-1).leave?.() === false) {
            history.go(stack.length - depth);
            return;
        }
        stack.length = depth;
        show();
    }

    /* a reload keeps the state of the entry it happened on: the first page's entry is the first page's again */
    if (history.state !== null) {
        history.replaceState(null, '');
    }
    window.addEventListener('popstate', onPop);

    return {
        push(page) {
            stack.push(page);
            if (stack.length > 1) {
                history.pushState({ page: stack.length }, '');
            }
            show();
        },

        top() {
            return stack.at(-1);
        },

        /* Back to the page at depth (1: the first), through the browser's history as the back gesture goes. */
        backTo(depth) {
            if (stack.length > depth) {
                history.go(depth - stack.length);
            }
        },

        destroy() {
            window.removeEventListener('popstate', onPop);
            container.replaceChildren();
        },
    };
}
