/* An HTML element with its properties (class, textContent, onclick, ...) and children. */
export function h(tag, props = {}, ...children) {
    const e = Object.assign(document.createElement(tag), props);

    e.append(...children);
    return e;
}
