/*
 * The device modules the app knows. Each is { id, name, filters, services, optionalServices, mount(container,
 * transport), unmount(), demo(container, params) }: filters are the browser chooser's for its devices, services the
 * ones they advertise, by which a connected device finds its module; mount() takes over the container with a
 * connected transport (shell/webble.js), demo() shows a fake device for ?demo=<state> and returns false for a state it
 * does not know.
 */

import mhp50 from './mhp50/index.js';

export const devices = [mhp50];
