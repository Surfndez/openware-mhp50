/*
 * Bluetooth of the plain build: the command channel of scpi.h for the phone app, over the Nordic UART Service of a
 * GATT server, in the Peripheral role of the WCH library (ble_lib.c starts it).
 *
 * The plate advertises, connectable, every 100 ms (the stock's 100-200 ms): the flags and the service's 128-bit UUID
 * in the advertising, its name MHP50-XXXXXXXX (the first 4 bytes of the chip UID) in the scan response and in the
 * GAP service. One phone at a time, no pairing and no bonds. What the phone writes into RX goes into the input of the
 * pipe SCPI_BLE; a write the input has no room for takes none of its bytes and is answered with an ATT error, so the
 * phone writes it again. The output goes out in notifications of TX, ATT MTU - 3 bytes at most (the MTU can reach
 * 247), while the phone has them on; a disconnect empties the pipe, and the advertising starts again.
 *
 * The connection interval the plate wants is 15-30 ms (inside Apple's rules for an accessory): the Peripheral Preferred
 * Connection Parameters of the GAP service say so, where the library's default (100-200 ms) made the bench's Linux
 * move the link to 200 ms, at which a 20-byte write with its answer takes most of a second; and a second after the
 * link is up the plate asks the central for it, for one that does not read that characteristic.
 *
 * Everything here runs in the main loop: the library calls the write callback and the state callback from
 * TMOS_SystemProcess(), which ble_poll() runs.
 */

#include "ble.h"

#include "ble_lib.h"
#include "log.h"
#include "scpi.h"

#define ADV_INTERVAL        160u        /* 625 us units: 100 ms */
#define BUF_MAX_LEN         251u        /* the largest the library takes: ATT MTU = BufMaxLen - 4 = 247 */
#define TX_NUM_EVENT        5u          /* packets a connection event may carry out: all BufNumber of them */
#define CONNECT_NUMBER      1u          /* one link as a peripheral (bits 0-1), none as a central */
#define NOTIFY_MAX          (BUF_MAX_LEN - 4u - 3u)
#define CHIP_UID            0x1FFFF7E8u
#define NAME_LEN            14u         /* MHP50-XXXXXXXX */
#define ATT_ERR_INPUT_FULL  0x80u       /* the first of the application's ATT error codes: the input is full */
#define CONN_INTERVAL_MIN   12u         /* 1.25 ms units: 15 ms */
#define CONN_INTERVAL_MAX   24u         /* 30 ms */
#define CONN_LATENCY        0u
#define CONN_TIMEOUT        400u        /* 10 ms units: 4 s */
#define PARAM_UPDATE_DELAY_MS   1000u

#define START_DEVICE_EVT    0x0001u
#define PARAM_UPDATE_EVT    0x0002u

/* The UUIDs of the Nordic UART Service, 6e40000N-b5a3-f393-e0a9-e50e24dcca9e, in the byte order of the air. */
#define NUS_BYTES(n)        0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0, 0x93, 0xF3, 0xA3, 0xB5, (n), 0x00, 0x40, 0x6E
#define NUS_UUID(n)         { NUS_BYTES(n) }

static const uint8_t service_uuid[ATT_UUID_SIZE] = NUS_UUID(0x01);
static const uint8_t rx_uuid[ATT_UUID_SIZE] = NUS_UUID(0x02);
static const uint8_t tx_uuid[ATT_UUID_SIZE] = NUS_UUID(0x03);

static const gattAttrType_t service = { ATT_UUID_SIZE, service_uuid };
static uint8_t rx_props = GATT_PROP_WRITE | GATT_PROP_WRITE_NO_RSP;
static uint8_t tx_props = GATT_PROP_NOTIFY;
static uint8_t rx_value, tx_value;      /* never read: the bytes go through the callback and the notifications */
static gattCharCfg_t tx_cfg[CONNECT_NUMBER];

enum { ATTR_SERVICE, ATTR_RX_DECL, ATTR_RX, ATTR_TX_DECL, ATTR_TX, ATTR_TX_CFG };

static gattAttribute_t attrs[] = {
    [ATTR_SERVICE] = { { ATT_BT_UUID_SIZE, primaryServiceUUID }, GATT_PERMIT_READ, 0, (uint8_t *)&service },
    [ATTR_RX_DECL] = { { ATT_BT_UUID_SIZE, characterUUID }, GATT_PERMIT_READ, 0, &rx_props },
    [ATTR_RX]      = { { ATT_UUID_SIZE, rx_uuid }, GATT_PERMIT_WRITE, 0, &rx_value },
    [ATTR_TX_DECL] = { { ATT_BT_UUID_SIZE, characterUUID }, GATT_PERMIT_READ, 0, &tx_props },
    [ATTR_TX]      = { { ATT_UUID_SIZE, tx_uuid }, 0, 0, &tx_value },
    [ATTR_TX_CFG]  = { { ATT_BT_UUID_SIZE, clientCharCfgUUID }, GATT_PERMIT_READ | GATT_PERMIT_WRITE, 0,
                       (uint8_t *)tx_cfg },
};

static uint8_t adv_data[] = {
    2, GAP_ADTYPE_FLAGS, GAP_ADTYPE_FLAGS_GENERAL | GAP_ADTYPE_FLAGS_BREDR_NOT_SUPPORTED,
    1 + ATT_UUID_SIZE, GAP_ADTYPE_128BIT_COMPLETE, NUS_BYTES(0x01),
};
static uint8_t scan_rsp[2u + NAME_LEN] = { 1 + NAME_LEN, GAP_ADTYPE_LOCAL_NAME_COMPLETE };
static char name[NAME_LEN + 1u];

static bool started;                    /* the library started: ble_poll() may run it */
static tmosTaskID task;
static uint16_t conn = INVALID_CONNHANDLE;
static uint16_t mtu_logged;
static uint8_t pending[NOTIFY_MAX];     /* bytes taken out of the pipe for a notification the library refused */
static uint16_t pending_len;

static uint8_t read_attr(uint16_t conn_handle, gattAttribute_t *attr, uint8_t *value, uint16_t *len, uint16_t offset,
                         uint16_t max_len, uint8_t method)
{
    (void)conn_handle, (void)attr, (void)value, (void)offset, (void)max_len, (void)method;
    *len = 0;
    return ATT_ERR_READ_NOT_PERMITTED;  /* the library answers the reads of the declarations and of the CCCD */
}

static uint8_t write_attr(uint16_t conn_handle, gattAttribute_t *attr, uint8_t *value, uint16_t len, uint16_t offset,
                          uint8_t method)
{
    (void)method;
    if (attr == &attrs[ATTR_TX_CFG]) {
        return GATTServApp_ProcessCCCWriteReq(conn_handle, attr, value, len, offset, GATT_CLIENT_CFG_NOTIFY);
    }
    if (attr != &attrs[ATTR_RX]) {
        return ATT_ERR_ATTR_NOT_FOUND;
    }
    if (offset != 0) {
        return ATT_ERR_ATTR_NOT_LONG;
    }
    return scpi_rx(SCPI_BLE, value, len) == len ? SUCCESS : ATT_ERR_INPUT_FULL;
}

static gattServiceCBs_t service_cbs = { read_attr, write_attr, NULL };

static void advertise(void)
{
    uint8_t on = TRUE;

    GAPRole_SetParameter(GAPROLE_ADVERT_ENABLED, sizeof(on), &on);
}

static void link_established(const gapEstLinkReqEvent_t *e)
{
    conn = e->connectionHandle;
    mtu_logged = 0;
    pending_len = 0;
    log_printf("ble: connected, interval %u.%02u ms\n", e->connInterval * 125u / 100u, e->connInterval * 125u % 100u);
    tmos_start_task(task, PARAM_UPDATE_EVT, MS1_TO_SYSTEM_TIME(PARAM_UPDATE_DELAY_MS));
}

static void param_updated(uint16_t conn_handle, uint16_t interval, uint16_t latency, uint16_t timeout)
{
    (void)conn_handle, (void)latency, (void)timeout;
    log_printf("ble: interval %u.%02u ms\n", interval * 125u / 100u, interval * 125u % 100u);
}

static void link_terminated(const gapTerminateLinkEvent_t *e)
{
    if (e->connectionHandle != conn) {
        return;
    }
    tmos_stop_task(task, PARAM_UPDATE_EVT);
    GATTServApp_InitCharCfg(conn, tx_cfg);
    conn = INVALID_CONNHANDLE;
    pending_len = 0;
    scpi_reset(SCPI_BLE);
    log_printf("ble: disconnected, reason 0x%02x\n", (unsigned)e->reason);
    advertise();
}

static void state_changed(gapRole_States_t state, gapRoleEvent_t *event)
{
    switch (state & GAPROLE_STATE_ADV_MASK) {
    case GAPROLE_ADVERTISING:
    case GAPROLE_WAITING:
        if (event->gap.opcode == GAP_LINK_TERMINATED_EVENT) {
            link_terminated(&event->linkTerminate);
        } else if (event->gap.opcode == GAP_MAKE_DISCOVERABLE_DONE_EVENT) {
            log_printf("ble: advertising as %s\n", name);
        }
        break;
    case GAPROLE_CONNECTED:
        if (event->gap.opcode == GAP_LINK_ESTABLISHED_EVENT) {
            link_established(&event->linkCmpl);
        }
        break;
    case GAPROLE_ERROR:
        log_printf("ble: GAP role error\n");
        break;
    default:
        break;
    }
}

static gapRolesCBs_t role_cbs = { state_changed, NULL, param_updated };
static gapBondCBs_t bond_cbs = { NULL, NULL, NULL };

static tmosEvents process_event(tmosTaskID task_id, tmosEvents events)
{
    (void)task_id;
    if (events & SYS_EVENT_MSG) {
        uint8_t *msg = tmos_msg_receive(task);

        if (msg != NULL) {
            tmos_msg_deallocate(msg);
        }
        return events ^ SYS_EVENT_MSG;
    }
    if (events & START_DEVICE_EVT) {
        GAPRole_PeripheralStartDevice(task, &bond_cbs, &role_cbs);
        return events ^ START_DEVICE_EVT;
    }
    if (events & PARAM_UPDATE_EVT) {
        if (conn != INVALID_CONNHANDLE) {
            GAPRole_PeripheralConnParamUpdateReq(conn, CONN_INTERVAL_MIN, CONN_INTERVAL_MAX, CONN_LATENCY, CONN_TIMEOUT,
                                                 task);
        }
        return events ^ PARAM_UPDATE_EVT;
    }
    return 0;
}

void ble_init(void)
{
    const volatile uint8_t *uid = (const volatile uint8_t *)CHIP_UID;
    uint8_t no_pairing = GAPBOND_PAIRING_MODE_NO_PAIRING;
    gapPeriConnectParams_t conn_params = { CONN_INTERVAL_MIN, CONN_INTERVAL_MAX, CONN_LATENCY, CONN_TIMEOUT };

    tmos_memcpy(name, "MHP50-", 6);
    for (unsigned i = 0; i < 4u; i++) {
        name[6u + 2u * i] = "0123456789ABCDEF"[uid[i] >> 4];
        name[7u + 2u * i] = "0123456789ABCDEF"[uid[i] & 0xFu];
    }
    tmos_memcpy(&scan_rsp[2], name, NAME_LEN);
    if (!ble_lib_start(BUF_MAX_LEN, TX_NUM_EVENT, CONNECT_NUMBER)) {
        return;
    }
    started = true;
    GAPRole_PeripheralInit();
    task = TMOS_ProcessEventRegister(process_event);
    advertise();
    GAPRole_SetParameter(GAPROLE_ADVERT_DATA, sizeof(adv_data), adv_data);
    GAPRole_SetParameter(GAPROLE_SCAN_RSP_DATA, sizeof(scan_rsp), scan_rsp);
    GAP_SetParamValue(TGAP_DISC_ADV_INT_MIN, ADV_INTERVAL);
    GAP_SetParamValue(TGAP_DISC_ADV_INT_MAX, ADV_INTERVAL);
    GAPBondMgr_SetParameter(GAPBOND_PERI_PAIRING_MODE, sizeof(no_pairing), &no_pairing);

    GGS_AddService(GATT_ALL_SERVICES);
    GATTServApp_AddService(GATT_ALL_SERVICES);
    GGS_SetParameter(GGS_DEVICE_NAME_ATT, NAME_LEN, name);
    GGS_SetParameter(GGS_PERI_CONN_PARAM_ATT, sizeof(conn_params), &conn_params);
    GATTServApp_InitCharCfg(INVALID_CONNHANDLE, tx_cfg);
    if (GATTServApp_RegisterService(attrs, GATT_NUM_ATTRS(attrs), GATT_MAX_ENCRYPT_KEY_SIZE, &service_cbs) != SUCCESS) {
        log_printf("ble: the service did not register, Bluetooth off\n");
        return;
    }
    tmos_set_event(task, START_DEVICE_EVT);
}

/* The output of the pipe into notifications, as many as the library takes now; one it refuses waits in pending. */
static void notify(void)
{
    uint16_t mtu = ATT_GetMTU(conn);

    if (mtu > mtu_logged) {                 /* it only grows on a link; a link just lost reads 23 again */
        log_printf("ble: ATT MTU %u\n", (unsigned)mtu);
        mtu_logged = mtu;
    }
    while (GATTServApp_ReadCharCfg(conn, tx_cfg) & GATT_CLIENT_CFG_NOTIFY) {
        attHandleValueNoti_t noti;

        if (pending_len == 0) {
            pending_len = (uint16_t)scpi_tx(SCPI_BLE, pending, mtu - 3u < NOTIFY_MAX ? mtu - 3u : NOTIFY_MAX);
            if (pending_len == 0) {
                return;
            }
        }
        noti.handle = attrs[ATTR_TX].handle;
        noti.len = pending_len;
        noti.pValue = GATT_bm_alloc(conn, ATT_HANDLE_VALUE_NOTI, pending_len, NULL, 0);
        if (noti.pValue == NULL) {
            return;
        }
        tmos_memcpy(noti.pValue, pending, pending_len);
        if (GATT_Notification(conn, &noti, FALSE) != SUCCESS) {
            GATT_bm_free((gattMsg_t *)&noti, ATT_HANDLE_VALUE_NOTI);
            return;
        }
        pending_len = 0;
    }
}

void ble_poll(void)
{
    if (!started) {
        return;
    }
    TMOS_SystemProcess();
    if (conn != INVALID_CONNHANDLE) {
        notify();
    }
}
