// FlipCop phone link: a custom BLE profile with one GATT service that carries
// protocol lines (fcproto.h) between FlipCop and the phone dashboard.
//
// While running, it replaces the Flipper's default BLE profile (like the BLE
// HID apps do) and uses its own bonding key file, so the official mobile app's
// bond is untouched. phonelink_stop() restores the default profile.
//
// Knows nothing about devices: the app feeds lines through the pump callback.
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    PhoneLinkStateOff = 0,
    PhoneLinkStateAdvertising, // waiting for the phone
    PhoneLinkStateConnected,   // phone connected (may not be paired/subscribed yet)
    PhoneLinkStateError,       // BT unavailable or profile failed to start
} PhoneLinkState;

typedef struct {
    // A complete line from the phone (no '\n'). Runs on the phonelink thread.
    void (*on_line)(void* ctx, const char* line);
    // Called on the phonelink thread whenever the phone is ready for data and
    // the queue has room: enqueue lines with phonelink_send().
    void (*on_pump)(void* ctx);
    // Link state changed. Runs on the BT service thread: keep it short.
    void (*on_state)(void* ctx, PhoneLinkState state);
    void* ctx;
} PhoneLinkCallbacks;

typedef struct PhoneLink PhoneLink;

// Start advertising "FlipCop <name>". Never returns NULL: check phonelink_state()
// for PhoneLinkStateError.
PhoneLink* phonelink_start(const PhoneLinkCallbacks* callbacks);
void phonelink_stop(PhoneLink* pl);

// Queue one line (copied; '\n' appended). False if the queue is full or the
// phone is not ready (not subscribed / not yet heard from on this connection).
bool phonelink_send(PhoneLink* pl, const char* line);
size_t phonelink_queue_free(PhoneLink* pl);
// True once the phone subscribed to notifications and sent its first command.
bool phonelink_ready(PhoneLink* pl);
PhoneLinkState phonelink_state(PhoneLink* pl);
