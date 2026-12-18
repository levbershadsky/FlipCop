// FlipCop phone link: custom BLE profile + GATT service (see phonelink.h).
//
// Wiring follows the firmware's own profiles (serial_profile.c / hid_profile.c,
// Unleashed unlshd-095): a FuriHalBleProfileTemplate started via bt_profile_start,
// a GATT service built with the furi_ble helpers, and a service event handler
// registered with the BLE event dispatcher.
#include "phonelink.h"
#include "fcproto.h"

#include <furi.h>
#include <furi_hal_bt.h>
#include <furi_hal_version.h>
#include <bt/bt_service/bt.h>
#include <gap.h>
#include <furi_ble/gatt.h>
#include <furi_ble/event_dispatcher.h>
#include <furi_ble/profile_interface.h>
#include <ble/core/ble_defs.h>
#include <ble/core/ble_std.h>
#include <storage/storage.h>
#include <string.h>
#include <stdio.h>

#define TAG "FlipCopLink"

#define PL_KEYS_DIR     "/ext/apps_data/flipcop"
#define PL_KEYS_PATH    PL_KEYS_DIR "/.phonelink.keys"
#define PL_CHUNK_MAX    240 // bytes per notification (ATT value), capped by MTU - 3
#define PL_CHUNK_MIN    20  // default ATT MTU 23 - 3
#define PL_QUEUE_LEN    16
#define PL_RX_BUF       512
#define PL_ADV_UUID16   0x3F0C // not 0x3080-0x3083: the official Flipper app claims those

// Thread flags
#define PL_FLAG_RX   (1UL << 0)
#define PL_FLAG_STOP (1UL << 1)
#define PL_FLAG_KICK (1UL << 2)
#define PL_FLAGS_ALL (PL_FLAG_RX | PL_FLAG_STOP | PL_FLAG_KICK)

// Not exported by the SDK headers (ble/ble.h): the HCI packet framing the event
// dispatcher hands to service handlers, and the vendor event codes we need.
typedef struct __attribute__((packed)) {
    uint8_t type;
    uint8_t data[1];
} PlHciUartPckt;

typedef struct __attribute__((packed)) {
    uint8_t evt;
    uint8_t plen;
    uint8_t data[1];
} PlHciEventPckt;

typedef struct __attribute__((packed)) {
    uint16_t ecode;
    uint8_t data[1];
} PlEvtBlecoreAci;

#define PL_ACI_GATT_ATTRIBUTE_MODIFIED_VSEVT_CODE 0x0C01U
#define PL_ACI_ATT_EXCHANGE_MTU_RESP_VSEVT_CODE   0x0C03U

// UUIDs, little-endian byte order as the stack expects.
// Service ef4dba2a-1115-4b38-8707-9457c3f85aa2
static const Service_UUID_t pl_service_uuid = {
    .Service_UUID_128 =
        {0xa2, 0x5a, 0xf8, 0xc3, 0x57, 0x94, 0x07, 0x87, 0x38, 0x4b, 0x15, 0x11, 0x2a, 0xba, 0x4d, 0xef},
};

typedef struct {
    const uint8_t* ptr;
    uint16_t len;
} PlChunk;

// TX value comes from a {ptr,len} chunk passed as `source` to
// ble_gatt_characteristic_update, giving variable-length notifications.
static bool pl_tx_data_cb(const void* context, const uint8_t** data, uint16_t* data_len) {
    if(data == NULL) { // init: report the maximum value size
        *data_len = PL_CHUNK_MAX;
        return false;
    }
    const PlChunk* chunk = context;
    *data = chunk ? chunk->ptr : NULL;
    *data_len = chunk ? chunk->len : 0;
    return false;
}

typedef enum {
    PlCharTx = 0,
    PlCharRx,
    PlCharCount,
} PlChar;

static const BleGattCharacteristicParams pl_chars[PlCharCount] = {
    // TX 6765971e-ad2f-43b0-93a1-3aa4dcda0ed3: Flipper -> phone (notify)
    [PlCharTx] =
        {.name = "FlipCop TX",
         .data_prop_type = FlipperGattCharacteristicDataCallback,
         .data.callback.fn = pl_tx_data_cb,
         .data.callback.context = NULL,
         .uuid.Char_UUID_128 =
             {0xd3, 0x0e, 0xda, 0xdc, 0xa4, 0x3a, 0xa1, 0x93, 0xb0, 0x43, 0x2f, 0xad, 0x1e, 0x97, 0x65, 0x67},
         .uuid_type = UUID_TYPE_128,
         .char_properties = CHAR_PROP_READ | CHAR_PROP_NOTIFY,
         .security_permissions = ATTR_PERMISSION_AUTHEN_READ,
         .gatt_evt_mask = GATT_DONT_NOTIFY_EVENTS,
         .is_variable = CHAR_VALUE_LEN_VARIABLE},
    // RX a2bfe26b-343f-40e8-b5c4-d63f26a5bbf2: phone -> Flipper (write)
    [PlCharRx] =
        {.name = "FlipCop RX",
         .data_prop_type = FlipperGattCharacteristicDataFixed,
         .data.fixed.length = PL_CHUNK_MAX,
         .uuid.Char_UUID_128 =
             {0xf2, 0xbb, 0xa5, 0x26, 0x3f, 0xd6, 0xc4, 0xb5, 0xe8, 0x40, 0x3f, 0x34, 0x6b, 0xe2, 0xbf, 0xa2},
         .uuid_type = UUID_TYPE_128,
         .char_properties = CHAR_PROP_WRITE | CHAR_PROP_WRITE_WITHOUT_RESP,
         .security_permissions = ATTR_PERMISSION_AUTHEN_READ | ATTR_PERMISSION_AUTHEN_WRITE,
         .gatt_evt_mask = GATT_NOTIFY_ATTRIBUTE_WRITE,
         .is_variable = CHAR_VALUE_LEN_VARIABLE},
};

struct PhoneLink {
    PhoneLinkCallbacks cb;
    Bt* bt;
    FuriHalBleProfileBase* profile;
    FuriThread* thread;
    FuriStreamBuffer* rx_stream;
    FuriMutex* q_mutex;

    // GATT (owned by the profile instance; valid while the profile runs)
    uint16_t svc_handle;
    BleGattCharacteristicInstance chars[PlCharCount];
    GapSvcEventHandler* evt_handler;

    // Link state, written from BLE/BT threads
    volatile PhoneLinkState state;
    volatile bool subscribed; // TX CCCD notifications enabled
    volatile bool heard;      // phone wrote at least one line on this connection
    volatile uint16_t mtu;    // negotiated ATT MTU, 0 = not exchanged
    volatile bool stopping;   // worker gone or going: event handler must not signal it

    // Outgoing line queue (q_mutex)
    char queue[PL_QUEUE_LEN][FCP_LINE_MAX + 2];
    uint8_t q_head, q_count;

    FcpAssembler rx_asm;
};

typedef struct {
    FuriHalBleProfileBase base;
    PhoneLink* pl;
} PlProfile;
_Static_assert(offsetof(PlProfile, base) == 0, "Wrong layout");

static void pl_reset_connection(PhoneLink* pl) {
    pl->subscribed = false;
    pl->heard = false;
    pl->mtu = 0;
    furi_mutex_acquire(pl->q_mutex, FuriWaitForever);
    pl->q_count = 0;
    furi_mutex_release(pl->q_mutex);
}

static void pl_kick(PhoneLink* pl, uint32_t flag) {
    if(!pl->stopping) furi_thread_flags_set(furi_thread_get_id(pl->thread), flag);
}

// BLE event thread: keep it short, never block.
static BleEventAckStatus pl_event_handler(void* event, void* context) {
    PhoneLink* pl = context;
    PlHciEventPckt* event_pckt = (PlHciEventPckt*)(((PlHciUartPckt*)event)->data);
    if(event_pckt->evt == HCI_DISCONNECTION_COMPLETE_EVT_CODE) {
        pl->subscribed = false;
        pl->heard = false;
        pl->mtu = 0;
        return BleEventNotAck; // gap must see it too (restarts advertising)
    }
    if(event_pckt->evt != HCI_VENDOR_SPECIFIC_DEBUG_EVT_CODE) return BleEventNotAck;

    PlEvtBlecoreAci* blecore_evt = (PlEvtBlecoreAci*)event_pckt->data;
    if(blecore_evt->ecode == PL_ACI_ATT_EXCHANGE_MTU_RESP_VSEVT_CODE) {
        aci_att_exchange_mtu_resp_event_rp0* mtu_evt = (void*)blecore_evt->data;
        pl->mtu = mtu_evt->Server_RX_MTU;
        return BleEventNotAck; // gap also tracks it
    }
    if(blecore_evt->ecode != PL_ACI_GATT_ATTRIBUTE_MODIFIED_VSEVT_CODE) return BleEventNotAck;

    aci_gatt_attribute_modified_event_rp0* mod = (void*)blecore_evt->data;
    if(mod->Attr_Handle == pl->chars[PlCharTx].handle + 2) {
        // TX client characteristic configuration descriptor: bit 0 = notify
        pl->subscribed = mod->Attr_Data_Length > 0 && (mod->Attr_Data[0] & 0x01);
        pl_kick(pl, PL_FLAG_KICK);
        return BleEventAckFlowEnable;
    }
    if(mod->Attr_Handle == pl->chars[PlCharRx].handle + 1) {
        size_t sent = furi_stream_buffer_send(
            pl->rx_stream, mod->Attr_Data, mod->Attr_Data_Length, 0);
        if(sent < mod->Attr_Data_Length) FURI_LOG_W(TAG, "RX overflow");
        pl_kick(pl, PL_FLAG_RX);
        return BleEventAckFlowEnable;
    }
    return BleEventNotAck;
}

// ---------------------------------------------------------------------------
// Profile template

static const FuriHalBleProfileTemplate pl_profile_template;

static FuriHalBleProfileBase* pl_profile_start(FuriHalBleProfileParams params) {
    PhoneLink* pl = params;
    PlProfile* profile = malloc(sizeof(PlProfile));
    profile->base.config = &pl_profile_template;
    profile->pl = pl;

    pl->evt_handler = ble_event_dispatcher_register_svc_handler(pl_event_handler, pl);
    if(!ble_gatt_service_add(
           UUID_TYPE_128, &pl_service_uuid, PRIMARY_SERVICE, 8, &pl->svc_handle)) {
        FURI_LOG_E(TAG, "Service add failed");
        pl->svc_handle = 0;
        return &profile->base;
    }
    for(size_t i = 0; i < PlCharCount; i++) {
        ble_gatt_characteristic_init(pl->svc_handle, &pl_chars[i], &pl->chars[i]);
    }
    return &profile->base;
}

static void pl_profile_stop(FuriHalBleProfileBase* base) {
    furi_check(base && base->config == &pl_profile_template);
    PhoneLink* pl = ((PlProfile*)base)->pl;
    if(pl->evt_handler) {
        ble_event_dispatcher_unregister_svc_handler(pl->evt_handler);
        pl->evt_handler = NULL;
    }
    if(pl->svc_handle) {
        for(size_t i = 0; i < PlCharCount; i++) {
            ble_gatt_characteristic_delete(pl->svc_handle, &pl->chars[i]);
        }
        ble_gatt_service_delete(pl->svc_handle);
        pl->svc_handle = 0;
    }
}

// Connection interval 7.5-45 ms, like the serial profile
static const GapConfig pl_gap_template = {
    .adv_service = {.UUID_Type = UUID_TYPE_16, .Service_UUID_16 = PL_ADV_UUID16},
    .appearance_char = 0x0000,
    .bonding_mode = true,
    .pairing_method = GapPairingPinCodeShow,
    .conn_param =
        {
            .conn_int_min = 0x06,
            .conn_int_max = 0x24,
            .slave_latency = 0,
            .supervisor_timeout = 0,
        },
};

static void pl_profile_get_gap_config(GapConfig* config, FuriHalBleProfileParams params) {
    UNUSED(params);
    furi_check(config);
    memcpy(config, &pl_gap_template, sizeof(GapConfig));
    // Own identity, distinct from the Flipper's default profile and the HID apps
    memcpy(config->mac_address, furi_hal_version_get_ble_mac(), sizeof(config->mac_address));
    config->mac_address[2] += 2;
    // adv_name[0] is the AD type byte (complete local name), as in the stock profiles
    const char* name = furi_hal_version_get_name_ptr();
    snprintf(
        config->adv_name,
        sizeof(config->adv_name),
        "%cFlipCop %s",
        furi_hal_version_get_ble_local_device_name_ptr()[0],
        name ? name : "");
}

static const FuriHalBleProfileTemplate pl_profile_template = {
    .start = pl_profile_start,
    .stop = pl_profile_stop,
    .get_gap_config = pl_profile_get_gap_config,
};

// ---------------------------------------------------------------------------
// Worker thread

static void pl_set_state(PhoneLink* pl, PhoneLinkState st) {
    if(pl->state == st) return;
    pl->state = st;
    if(pl->cb.on_state) pl->cb.on_state(pl->cb.ctx, st);
}

static void pl_bt_status_cb(BtStatus status, void* context) {
    PhoneLink* pl = context;
    if(status == BtStatusConnected) {
        pl_set_state(pl, PhoneLinkStateConnected);
    } else if(status == BtStatusAdvertising) {
        pl_set_state(pl, PhoneLinkStateAdvertising);
    } else {
        pl_set_state(pl, PhoneLinkStateError);
    }
    if(status != BtStatusConnected) {
        pl->subscribed = false;
        pl->heard = false;
    }
}

static void pl_on_rx_line(void* ctx, const char* line) {
    PhoneLink* pl = ctx;
    pl->heard = true;
    if(pl->cb.on_line) pl->cb.on_line(pl->cb.ctx, line);
}

bool phonelink_ready(PhoneLink* pl) {
    return pl->state == PhoneLinkStateConnected && pl->subscribed && pl->heard &&
           pl->svc_handle != 0;
}

static uint16_t pl_chunk_size(PhoneLink* pl) {
    uint16_t mtu = pl->mtu;
    if(mtu < PL_CHUNK_MIN + 3) return PL_CHUNK_MIN;
    uint16_t n = mtu - 3;
    return n > PL_CHUNK_MAX ? PL_CHUNK_MAX : n;
}

// Send one queued line as one or more notifications. False on BLE failure.
static bool pl_transmit(PhoneLink* pl, const char* line) {
    size_t len = strlen(line);
    uint16_t chunk_max = pl_chunk_size(pl);
    for(size_t off = 0; off < len;) {
        if(!phonelink_ready(pl)) return false;
        PlChunk chunk = {
            .ptr = (const uint8_t*)line + off,
            .len = (uint16_t)MIN((size_t)chunk_max, len - off),
        };
        // Returns true on failure (sic)
        if(ble_gatt_characteristic_update(pl->svc_handle, &pl->chars[PlCharTx], &chunk)) {
            return false;
        }
        off += chunk.len;
    }
    return true;
}

static int32_t pl_thread(void* context) {
    PhoneLink* pl = context;
    static char line[FCP_LINE_MAX + 2];
    uint8_t rx_buf[64];

    while(true) {
        uint32_t flags = furi_thread_flags_wait(PL_FLAGS_ALL, FuriFlagWaitAny, 50);
        if(!(flags & FuriFlagError) && (flags & PL_FLAG_STOP)) break;

        size_t n;
        while((n = furi_stream_buffer_receive(pl->rx_stream, rx_buf, sizeof(rx_buf), 0)) > 0) {
            fcp_asm_feed(&pl->rx_asm, rx_buf, n, pl_on_rx_line, pl);
        }

        if(!phonelink_ready(pl)) continue;
        if(pl->cb.on_pump) pl->cb.on_pump(pl->cb.ctx);

        // Drain the queue (the pump refills it on the next pass)
        while(phonelink_ready(pl)) {
            bool have = false;
            furi_mutex_acquire(pl->q_mutex, FuriWaitForever);
            if(pl->q_count) {
                strcpy(line, pl->queue[pl->q_head]);
                pl->q_head = (pl->q_head + 1) % PL_QUEUE_LEN;
                pl->q_count--;
                have = true;
            }
            furi_mutex_release(pl->q_mutex);
            if(!have) break;
            if(!pl_transmit(pl, line)) {
                FURI_LOG_W(TAG, "TX failed, dropping queue");
                furi_mutex_acquire(pl->q_mutex, FuriWaitForever);
                pl->q_count = 0;
                furi_mutex_release(pl->q_mutex);
                break;
            }
            if(furi_thread_flags_get() & PL_FLAG_STOP) break;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Public API

bool phonelink_send(PhoneLink* pl, const char* line) {
    if(!phonelink_ready(pl)) return false;
    size_t len = strlen(line);
    if(len > FCP_LINE_MAX) return false;
    bool ok = false;
    furi_mutex_acquire(pl->q_mutex, FuriWaitForever);
    if(pl->q_count < PL_QUEUE_LEN) {
        uint8_t slot = (pl->q_head + pl->q_count) % PL_QUEUE_LEN;
        memcpy(pl->queue[slot], line, len);
        pl->queue[slot][len] = '\n';
        pl->queue[slot][len + 1] = '\0';
        pl->q_count++;
        ok = true;
    }
    furi_mutex_release(pl->q_mutex);
    return ok;
}

size_t phonelink_queue_free(PhoneLink* pl) {
    furi_mutex_acquire(pl->q_mutex, FuriWaitForever);
    size_t n = PL_QUEUE_LEN - pl->q_count;
    furi_mutex_release(pl->q_mutex);
    return n;
}

PhoneLinkState phonelink_state(PhoneLink* pl) {
    return pl->state;
}

PhoneLink* phonelink_start(const PhoneLinkCallbacks* callbacks) {
    PhoneLink* pl = malloc(sizeof(PhoneLink));
    memset(pl, 0, sizeof(PhoneLink));
    pl->cb = *callbacks;
    pl->state = PhoneLinkStateOff;
    pl->rx_stream = furi_stream_buffer_alloc(PL_RX_BUF, 1);
    pl->q_mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    fcp_asm_init(&pl->rx_asm);
    pl->thread = furi_thread_alloc_ex("FlipCopLink", 4 * 1024, pl_thread, pl);
    furi_thread_start(pl->thread);

    pl->bt = furi_record_open(RECORD_BT);
    // Drop whatever is connected to the default profile, then swap profiles
    bt_disconnect(pl->bt);
    furi_delay_ms(200);

    Storage* storage = furi_record_open(RECORD_STORAGE);
    storage_common_mkdir(storage, PL_KEYS_DIR);
    furi_record_close(RECORD_STORAGE);
    bt_keys_storage_set_storage_path(pl->bt, PL_KEYS_PATH);

    pl->profile = bt_profile_start(pl->bt, &pl_profile_template, pl);
    if(!pl->profile || !pl->svc_handle) {
        FURI_LOG_E(TAG, "Profile start failed");
        pl_set_state(pl, PhoneLinkStateError);
    } else {
        furi_hal_bt_start_advertising();
        pl_set_state(pl, PhoneLinkStateAdvertising);
        bt_set_status_changed_callback(pl->bt, pl_bt_status_cb, pl);
    }
    return pl;
}

void phonelink_stop(PhoneLink* pl) {
    furi_check(pl);
    // Stop the worker first: it touches the GATT instances the profile owns.
    // The BLE event handler stays registered until the profile is restored below,
    // so it must stop signalling the worker before the worker goes away.
    pl->stopping = true;
    furi_thread_flags_set(furi_thread_get_id(pl->thread), PL_FLAG_STOP);
    furi_thread_join(pl->thread);

    bt_set_status_changed_callback(pl->bt, NULL, NULL);
    bt_disconnect(pl->bt);
    furi_delay_ms(200);
    bt_keys_storage_set_default_path(pl->bt);
    // Calls pl_profile_stop (unregisters the handler, deletes the service)
    if(!bt_profile_restore_default(pl->bt)) FURI_LOG_E(TAG, "Default profile restore failed");
    furi_record_close(RECORD_BT);

    furi_thread_free(pl->thread);
    pl_reset_connection(pl);
    furi_stream_buffer_free(pl->rx_stream);
    furi_mutex_free(pl->q_mutex);
    free(pl);
}
