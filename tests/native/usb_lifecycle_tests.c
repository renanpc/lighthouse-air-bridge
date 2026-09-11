/* Exercise actual driver teardown code with deterministic USB failures. */
#include <assert.h>
#include <stdio.h>
#include <libusb.h>

static int submit_result, submits, cancels, frees, releases;
static struct libusb_transfer *pending;
static int test_submit(struct libusb_transfer *tx);
static int test_cancel(struct libusb_transfer *tx);
static void test_free(struct libusb_transfer *tx);
static int test_release(libusb_device_handle *h, int iface);
static int test_clear(libusb_device_handle *h, unsigned char endpoint);
#define libusb_submit_transfer test_submit
#define libusb_cancel_transfer test_cancel
#define libusb_free_transfer test_free
#define libusb_release_interface test_release
#define libusb_clear_halt test_clear
#include "driver_vive.c"
#undef libusb_submit_transfer
#undef libusb_cancel_transfer
#undef libusb_free_transfer
#undef libusb_release_interface
#undef libusb_clear_halt

static int test_submit(struct libusb_transfer *tx) {
    submits++;
    if (!submit_result) { assert(!pending); pending = tx; }
    return submit_result;
}
static int test_cancel(struct libusb_transfer *tx) {
    cancels++;
    return pending == tx ? 0 : LIBUSB_ERROR_NOT_FOUND;
}
static void test_free(struct libusb_transfer *tx) {
    assert(tx != pending);
    frees++;
    libusb_free_transfer(tx);
}
static int test_release(libusb_device_handle *h, int iface) {
    (void)h; (void)iface; releases++; return 0;
}
static int test_clear(libusb_device_handle *h, unsigned char endpoint) {
    (void)h; (void)endpoint; return 0;
}
static void quiet_log(SurviveContext *ctx, SurviveLogLevel level, const char *message) {
    (void)ctx; (void)level; (void)message;
}
static void init_usb(SurviveViveData *sv, struct SurviveUSBInfo *u) {
    memset(u, 0, sizeof(*u));
    u->viveData = sv;
    u->device_info = find_known_device(sv->ctx, 0x28de, 0x2101);
    assert(u->device_info);
    u->android_fd = survive_android_fd_empty();
    submits = cancels = frees = releases = 0;
    submit_result = LIBUSB_ERROR_NO_DEVICE;
    assert(!pending);
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    char *argv[] = {"usb-lifecycle-test", "--configfile", "/data/local/tmp/pimax_usb_lifecycle_test.cfg"};
    SurviveContext *ctx = survive_init_with_logger(3, argv, NULL, quiet_log);
    assert(ctx && survive_startup(ctx) == 0);
    SurviveViveData sv = {.ctx = ctx};
    struct SurviveUSBInfo u;

    init_usb(&sv, &u);
    assert(survive_start_get_config(&sv, &u, 0) == 0);
    assert(u.active_transfers == 1);
    survive_close_usb_device(&u);
    assert(u.cfg_user == NULL && u.active_transfers == 0 && u.request_close);
    assert(submits == 0 && cancels == 0 && frees == 1);
    survive_close_usb_device(&u);
    assert(frees == 1);
    puts("PASS detach before first config submit: no orphan and idempotent close");

    init_usb(&sv, &u);
    assert(survive_start_get_config(&sv, &u, 0) == 0);
    submit_result = 0;
    assert(survive_config_submit(&u) == 0);
    struct libusb_transfer *tx = pending;
    survive_close_usb_device(&u);
    assert(u.active_transfers == 1 && u.cfg_user && cancels == 1 && frees == 0);
    pending = NULL;
    tx->status = LIBUSB_TRANSFER_CANCELLED;
    handle_config_tx(tx);
    assert(u.active_transfers == 0 && !u.cfg_user && u.request_close && frees == 1);
    puts("PASS active config detach: free only after cancellation callback");

    init_usb(&sv, &u);
    assert(survive_start_get_config(&sv, &u, 0) == 0);
    submit_result = 0;
    assert(survive_config_submit(&u) == 0);
    tx = pending;
    pending = NULL;
    tx->status = LIBUSB_TRANSFER_TIMED_OUT;
    handle_config_tx(tx);
    assert(u.cfg_user && !u.cfg_user->in_flight && u.nextCfgSubmitTime >= 0);
    survive_close_usb_device(&u);
    assert(u.active_transfers == 0 && !u.cfg_user && u.request_close);
    assert(submits == 1 && cancels == 0 && frees == 1);
    puts("PASS detach during config retry delay: no resubmit to removed device");

    init_usb(&sv, &u);
    assert(survive_start_get_config(&sv, &u, 0) == 0);
    submit_result = 0;
    assert(survive_config_submit(&u) == 0);
    tx = pending;
    pending = NULL;
    tx->status = LIBUSB_TRANSFER_NO_DEVICE;
    handle_config_tx(tx);
    assert(u.active_transfers == 0 && !u.cfg_user && u.request_close);
    assert(u.interface_cnt == 0 && frees == 1);
    puts("PASS config device loss: no interrupt readers attached to removed device");

    init_usb(&sv, &u);
    assert(survive_start_get_config(&sv, &u, 0) == 0);
    u.nextCfgSubmitTime = 0;
    survive_config_poll(&u);
    assert(u.active_transfers == 0 && !u.cfg_user && u.request_close && frees == 1);
    puts("PASS config submission failure: exact cleanup without a missing callback");

    init_usb(&sv, &u);
    assert(AttachInterface(&sv, &u, u.device_info->endpoints, NULL, survive_data_cb) != 0);
    assert(u.active_transfers == 0 && !u.interfaces[0].transfer && frees == 1);
    survive_close_usb_device(&u);
    assert(u.request_close);
    puts("PASS interrupt submission failure: no phantom active transfer");

    /* Exercise real RF dispatch without optical samples or physical USB.
       A v2 startup heartbeat has one flag byte and no input/IMU payload. */
    init_usb(&sv, &u);
    SurviveObject controller = {.ctx = ctx, .driver = &u, .conf = "{}",
        .object_type = SURVIVE_OBJECT_TYPE_CONTROLLER,
        .object_subtype = SURVIVE_OBJECT_SUBTYPE_KNUCKLES_R};
    strcpy(controller.codename, "WM1");
    u.so = &controller;
    u.nextCfgSubmitTime = -1;
    ctx->lh_version = 0;
    uint8_t rf_buffer[64] = {0};
    SurviveUSBInterface rf = {.ctx = ctx, .assoc_obj = &controller, .usbInfo = &u,
        .which_interface_am_i = USB_IF_WATCHMAN2, .buffer = rf_buffer};
    rf.buffer[0] = VIVE_REPORT_RF_WATCHMAN;
    rf.buffer[2] = 2; /* Size includes the low timestamp byte and flags. */
    rf.buffer[4] = 0xe2;
    for (int n = 0; n < 5; ++n) {
        rf.actual_len = n;
        survive_data_cb_locked(1000, &rf);
        assert(!controller.ison);
    }
    rf.actual_len = 30;
    rf.buffer[2] = 0;
    survive_data_cb_locked(1000, &rf);
    assert(!controller.ison);
    rf.buffer[2] = 28;
    survive_data_cb_locked(1000, &rf);
    assert(!controller.ison);
    puts("PASS empty/truncated/oversized RF frames cannot mark a controller on");

    rf.buffer[2] = 2;
    survive_data_cb_locked(1000, &rf);
    assert(controller.ison);
    rf.buffer[0] = VIVE_REPORT_RF_TURN_OFF;
    rf.actual_len = 2;
    survive_data_cb_locked(2000, &rf);
    assert(!controller.ison);
    rf.buffer[0] = VIVE_REPORT_RF_WATCHMAN;
    rf.actual_len = 30;
    survive_data_cb_locked(3000, &rf);
    assert(controller.ison);
    puts("PASS RF live -> shutdown -> live restores controller radio status");

    controller.ison = 0;
    rf.buffer[0] = VIVE_REPORT_RF_WATCHMANx2;
    rf.buffer[2] = 0; /* Invalid first frame; valid second frame. */
    rf.buffer[31] = 2;
    rf.buffer[33] = 0xe2;
    rf.actual_len = 59;
    survive_data_cb_locked(4000, &rf);
    assert(controller.ison);
    controller.ison = 0;
    rf.actual_len = 33; /* Second frame is missing its declared flag byte. */
    survive_data_cb_locked(5000, &rf);
    assert(!controller.ison);
    puts("PASS dual RF reports validate the second frame independently");

    controller.ison = 1;
    survive_close_usb_device(&u);
    assert(!controller.ison && u.request_close);
    puts("PASS USB teardown clears the last-reported controller radio state");

    survive_close(ctx);
    return 0;
}
