/*
 * The Web Bluetooth transport, the only user of navigator.bluetooth. requestTransport() asks the browser's chooser for a
 * device (it must run from a user's tap) and gives the transport a device module's link uses:
 *   connect()            connects and finds the characteristics of the services asked for; resolves to { services,
 *                        characteristics }, the UUIDs found, at once with the same while connected
 *   read(uuid)           resolves to a DataView of the value (long values are read by offset by the browser)
 *   write(uuid, u8a)     a write request; resolves on the device's answer
 *   send(uuid, u8a)      writes with response, in pieces of WRITE_PIECE bytes one after the other; a piece the device
 *                        refuses with a GATT error (its input has no room) goes again RETRY_MS later, until the
 *                        device takes it, disconnects, or has refused it for GIVE_UP_MS; resolves once the last has
 *                        been taken. A write without response would lose the bytes of a full input unseen.
 *   notify(uuid, cb)     turns the characteristic's notifications on; cb(u8a) for each value notified in this
 *                        connection; resolves once they are on
 *   onDisconnect(cb)     cb() at every disconnect
 *   disconnect()
 */

/* The browser has Web Bluetooth. */
export const hasWebBluetooth = 'bluetooth' in navigator;

/* What a write carries at the least ATT MTU, 23 bytes less the 3 of its header. */
const WRITE_PIECE = 20;
const RETRY_MS = 50;                /* a piece refused is sent again this long after */
const GIVE_UP_MS = 10000;           /* a device that refuses one piece this long is stuck: the send fails */

const sleep = (ms) => new Promise((resolve) => {
    setTimeout(resolve, ms);
});

/*
 * filters: requestDevice's, each with its services ({ services: [uuid], namePrefix? }); optionalServices: the other
 * services a module uses.
 */
export async function requestTransport(filters, optionalServices) {
    const device = await navigator.bluetooth.requestDevice({ filters, optionalServices });
    const services = [...new Set([...filters.flatMap((f) => f.services ?? []), ...optionalServices])];

    return createTransport(device, services);
}

function createTransport(device, services) {
    let found = null;               /* what connect() found in this connection; null while not connected */
    let chars = new Map();

    device.addEventListener('gattserverdisconnected', () => {
        found = null;
        chars = new Map();
    });

    return {
        async connect() {
            if (found !== null && device.gatt.connected) {
                return found;
            }
            const server = await device.gatt.connect();
            const got = [];
            const map = new Map();

            for (const uuid of services) {
                let service;

                try {
                    service = await server.getPrimaryService(uuid);
                } catch {
                    continue;               /* the device has no such service */
                }
                got.push(uuid);
                for (const c of await service.getCharacteristics()) {
                    /* the spec's UUIDs are lower case; under Bluefy on iOS all were found and none matched ours */
                    map.set(c.uuid.toLowerCase(), c);
                }
            }
            chars = map;
            found = { services: got, characteristics: [...map.keys()] };
            return found;
        },

        read(uuid) {
            return chars.get(uuid).readValue();
        },

        write(uuid, bytes) {
            return chars.get(uuid).writeValueWithResponse(bytes);
        },

        async send(uuid, bytes) {
            const c = chars.get(uuid);

            for (let i = 0; i < bytes.length; i += WRITE_PIECE) {
                const piece = bytes.subarray(i, i + WRITE_PIECE);
                const since = performance.now();

                for (;;) {
                    try {
                        await c.writeValueWithResponse(piece);
                        break;
                    } catch (e) {
                        /* the device's input is full: it takes the piece once it has room; a disconnect ends it */
                        if (!device.gatt.connected || found === null || performance.now() - since >= GIVE_UP_MS) {
                            throw e;
                        }
                        await sleep(RETRY_MS);
                    }
                }
            }
        },

        async notify(uuid, cb) {
            const c = chars.get(uuid);

            /* the handler property, not a listener: a characteristic the browser hands out again keeps one */
            c.oncharacteristicvaluechanged = (e) => {
                const v = e.target.value;

                cb(new Uint8Array(v.buffer.slice(v.byteOffset, v.byteOffset + v.byteLength)));
            };
            await c.startNotifications();
        },

        onDisconnect(cb) {
            device.addEventListener('gattserverdisconnected', () => cb());
        },

        disconnect() {
            if (device.gatt.connected) {
                device.gatt.disconnect();
            }
        },
    };
}
