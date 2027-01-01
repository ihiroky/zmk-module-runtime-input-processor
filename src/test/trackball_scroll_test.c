/*
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Test only: drives the Studio RPC handler through the registered custom
 * subsystem after custom settings are loaded.
 */

#include <string.h>

#include <pb_decode.h>
#include <pb_encode.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/iterable_sections.h>

#include <cormoran/zmk/custom_settings.h>
#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zmk/keymap.h>
#include <zmk/pointing/input_processor_runtime.h>
#include <zmk/pointing/trackball_scroll.h>
#include <cormoran/rip/custom.pb.h>
#include <rokibo/trackball/trackball.pb.h>
#include <zmk/event_manager.h>
#include <zmk/studio/core.h>
#include <zmk/studio/custom.h>
#include <zmk/studio/rpc.h>

#include "fake_settings.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

int zmk_input_processor_runtime_test_apply_legacy_v1(const struct device *dev);

typedef rokibo_trackball_Request Request;
typedef rokibo_trackball_Response Response;

static bool read_payload(pb_istream_t *stream, const pb_field_t *field, void **arg) {
    pb_istream_t *payload = *arg;
    static uint8_t bytes[128];
    size_t size = stream->bytes_left;
    if (size > sizeof(bytes) || !pb_read(stream, bytes, size)) {
        return false;
    }
    *payload = pb_istream_from_buffer(bytes, size);
    return true;
}

static bool call_subsystem(const char *name, const pb_msgdesc_t *request_fields,
                           const void *request, const pb_msgdesc_t *response_fields,
                           void *response) {
    const struct zmk_rpc_custom_subsystem *found = NULL;
    STRUCT_SECTION_FOREACH(zmk_rpc_custom_subsystem, subsystem) {
        if (strcmp(subsystem->identifier, name) == 0) {
            found = subsystem;
        }
    }
    if (!found) {
        return false;
    }

    zmk_custom_CallRequest raw = zmk_custom_CallRequest_init_zero;
    pb_ostream_t out = pb_ostream_from_buffer(raw.payload.bytes, sizeof(raw.payload.bytes));
    if (!pb_encode(&out, request_fields, request)) {
        return false;
    }
    raw.payload.size = out.bytes_written;

    zmk_custom_CallResponse wrapped = zmk_custom_CallResponse_init_zero;
    if (!found->handler(&raw, &wrapped.payload)) {
        return false;
    }
    uint8_t encoded[160];
    out = pb_ostream_from_buffer(encoded, sizeof(encoded));
    if (!pb_encode(&out, zmk_custom_CallResponse_fields, &wrapped)) {
        return false;
    }

    pb_istream_t payload;
    zmk_custom_CallResponse unwrapped = zmk_custom_CallResponse_init_zero;
    unwrapped.payload.funcs.decode = read_payload;
    unwrapped.payload.arg = &payload;
    pb_istream_t in = pb_istream_from_buffer(encoded, out.bytes_written);
    return pb_decode(&in, zmk_custom_CallResponse_fields, &unwrapped) &&
           pb_decode(&payload, response_fields, response);
}

static bool call(const Request *request, Response *response) {
    *response = (Response)rokibo_trackball_Response_init_zero;
    return call_subsystem("rokibo__trackball", rokibo_trackball_Request_fields, request,
                          rokibo_trackball_Response_fields, response);
}

/* Returns the error code, or -1 if the request succeeded. */
static int call_rip(cormoran_rip_Request request) {
    cormoran_rip_Response response = cormoran_rip_Response_init_zero;
    if (!call_subsystem("cormoran_rip", cormoran_rip_Request_fields, &request,
                        cormoran_rip_Response_fields, &response)) {
        return -2;
    }
    return response.which_response_type == cormoran_rip_Response_error_tag
               ? (int)response.response_type.error.code
               : -1;
}

#define EXPECT(cond, name)                                                                         \
    do {                                                                                           \
        if (cond) {                                                                                \
            LOG_INF("PASS: %s", name);                                                             \
        } else {                                                                                   \
            LOG_ERR("FAIL: %s", name);                                                             \
        }                                                                                          \
    } while (0)

static void run(void) {
    Request req;
    Response resp;
    const rokibo_trackball_Info *info = &resp.response_type.info;

    req = (Request){.which_request_type = rokibo_trackball_Request_get_info_tag};
    EXPECT(call(&req, &resp) && resp.which_response_type == rokibo_trackball_Response_info_tag &&
               info->config.scroll_layers == BIT(1) && info->config.scroll_tick == 16 &&
               info->config.invert_scroll_x && !info->unsaved && info->layer_count == 2,
           "get info reports the devicetree settings");

    req = (Request){.which_request_type = rokibo_trackball_Request_set_config_tag,
                    .request_type.set_config = {
                        .has_config = true, .config = {.scroll_layers = BIT(5), .scroll_tick = 8}}};
    EXPECT(call(&req, &resp) && resp.which_response_type == rokibo_trackball_Response_error_tag,
           "set rejects a layer the keymap does not have");

    req.request_type.set_config.config.scroll_layers = BIT(0) | BIT(1);
    EXPECT(call(&req, &resp) && info->unsaved && info->config.scroll_layers == 3 &&
               info->config.scroll_tick == 16 && info->config.invert_scroll_x &&
               info->defaults.scroll_tick == 16,
           "set changes only the scroll layers in RAM");

    const struct device *const settings =
        DEVICE_DT_GET(DT_NODELABEL(scroll_runtime_input_processor));
    const struct device *const trackball = DEVICE_DT_GET(DT_NODELABEL(trackball_motion));
    EXPECT(zmk_trackball_scroll_layers(settings, false) == 3,
           "the runtime scroll processor holds the new mask");

    struct input_event x = {.type = INPUT_EV_REL, .code = INPUT_REL_X, .value = 17};
    struct input_event y = {.type = INPUT_EV_REL, .code = INPUT_REL_Y, .value = 17, .sync = true};
    int x_ret = zmk_input_processor_handle_event(trackball, &x, 0, 0, NULL);
    int y_ret = zmk_input_processor_handle_event(trackball, &y, 0, 0, NULL);
    EXPECT(x_ret == ZMK_INPUT_PROC_STOP && y_ret == ZMK_INPUT_PROC_CONTINUE &&
               y.code == INPUT_REL_WHEEL && y.value == -1,
           "a paired report waits for sync and gives priority to vertical scrolling");

    struct input_event horizontal = {
        .type = INPUT_EV_REL,
        .code = INPUT_REL_X,
        .value = 8,
        .sync = true,
    };
    int below = zmk_input_processor_handle_event(trackball, &horizontal, 0, 0, NULL);
    horizontal.value = 9;
    int above = zmk_input_processor_handle_event(trackball, &horizontal, 0, 0, NULL);
    EXPECT(below == ZMK_INPUT_PROC_STOP && above == ZMK_INPUT_PROC_CONTINUE &&
               horizontal.code == INPUT_REL_HWHEEL && horizontal.value == 1,
           "horizontal movement accumulates to one inverted wheel tick");

    EXPECT(zmk_input_processor_runtime_set_scaling(
               settings, 3, 2, ZMK_INPUT_PROCESSOR_RUNTIME_WRITE_MODE_MEMORY) == 0,
           "a scale ratio can be staged on the same processor");

    req = (Request){.which_request_type = rokibo_trackball_Request_save_tag};
    EXPECT(call(&req, &resp) && resp.which_response_type == rokibo_trackball_Response_info_tag &&
               !info->unsaved,
           "save commits the combined settings");
    struct zmk_custom_setting_value saved;
    EXPECT(zmk_custom_setting_read_by_key("cormoran_rip", "scroll", &saved) == 0 &&
               saved.type == ZMK_CUSTOM_SETTING_VALUE_TYPE_BYTES && saved.size > 1 &&
               saved.bytes_value[0] == 4,
           "save writes the scroll processor's versioned settings");

    req = (Request){.which_request_type = rokibo_trackball_Request_set_config_tag,
                    .request_type.set_config = {.has_config = true}};
    EXPECT(call(&req, &resp) && info->unsaved, "zero disables scrolling");
    struct input_event cursor = {
        .type = INPUT_EV_REL,
        .code = INPUT_REL_Y,
        .value = 20,
        .sync = true,
    };
    EXPECT(zmk_input_processor_handle_event(trackball, &cursor, 0, 0, NULL) ==
                   ZMK_INPUT_PROC_CONTINUE &&
               cursor.code == INPUT_REL_Y,
           "an empty mask preserves cursor motion");

    req = (Request){.which_request_type = rokibo_trackball_Request_discard_tag};
    EXPECT(call(&req, &resp) && !info->unsaved && info->config.scroll_layers == 3,
           "discard restores the saved mask");
    struct zmk_input_processor_runtime_config scaling;
    EXPECT(zmk_input_processor_runtime_get_config(settings, NULL, &scaling) == 0 &&
               scaling.scale_multiplier == 3 && scaling.scale_divisor == 2,
           "the stored mask and scale ratio reload together");
    EXPECT(zmk_input_processor_runtime_test_apply_legacy_v1(settings) == 0 &&
               zmk_trackball_scroll_layers(settings, false) == BIT(1) &&
               zmk_input_processor_runtime_get_config(settings, NULL, &scaling) == 0 &&
               scaling.scale_multiplier == 3 && scaling.scale_divisor == 2,
           "old scaling records keep their ratio and use the default layer mask");
    EXPECT(zmk_trackball_scroll_layers_set(settings, BIT(0)) == 0 &&
               zmk_keymap_layer_activate(1, false) == 0,
           "the mask can select only the lower layer");
    EXPECT(zmk_input_processor_handle_event(trackball, &cursor, 0, 0, NULL) ==
                   ZMK_INPUT_PROC_CONTINUE &&
               cursor.code == INPUT_REL_Y,
           "an active lower layer does not trigger scrolling under a higher layer");
}

static const struct device *const scroll =
    DEVICE_DT_GET(DT_NODELABEL(scroll_runtime_input_processor));
static const struct device *const pointer =
    DEVICE_DT_GET(DT_NODELABEL(mouse_runtime_input_processor));

static bool apply(rokibo_trackball_ApplyRequest values, Response *resp) {
    const Request req = {.which_request_type = rokibo_trackball_Request_apply_tag,
                         .request_type.apply = values};
    return call(&req, resp);
}

static bool apply_ok(rokibo_trackball_ApplyRequest values, Response *resp) {
    return apply(values, resp) && resp->which_response_type == rokibo_trackball_Response_info_tag &&
           !resp->response_type.info.unsaved;
}

static bool apply_fails(rokibo_trackball_ApplyRequest values, rokibo_trackball_ErrorCode code) {
    Response resp;
    return apply(values, &resp) &&
           resp.which_response_type == rokibo_trackball_Response_error_tag &&
           resp.response_type.error.code == code;
}

static rokibo_trackball_Info get_info(void) {
    const Request req = {.which_request_type = rokibo_trackball_Request_get_info_tag};
    Response resp;
    return call(&req, &resp) ? resp.response_type.info
                             : (rokibo_trackball_Info)rokibo_trackball_Info_init_zero;
}

static bool holds(uint32_t layers, uint32_t scroll_n, uint32_t scroll_d, uint32_t pointer_n,
                  uint32_t pointer_d) {
    const rokibo_trackball_Info info = get_info();
    const rokibo_trackball_Config *config = &info.config;
    return config->scroll_layers == layers && config->scroll_scale.numerator == scroll_n &&
           config->scroll_scale.denominator == scroll_d &&
           config->pointer_scale.numerator == pointer_n &&
           config->pointer_scale.denominator == pointer_d;
}

/* Whether the stored records, and not just RAM, give these values. */
static bool stores(uint32_t layers, uint32_t scroll_n, uint32_t scroll_d, uint32_t pointer_n,
                   uint32_t pointer_d) {
    return settings_load_subtree(NULL) == 0 && zmk_trackball_scroll_settings_discard(scroll) == 0 &&
           zmk_trackball_scroll_settings_discard(pointer) == 0 &&
           holds(layers, scroll_n, scroll_d, pointer_n, pointer_d);
}

static bool custom_setting_unsaved(const char *key) {
    return zmk_custom_setting_has_unsaved_value(zmk_custom_setting_find("cormoran_rip", key));
}

#define LAYERS(mask) .has_scroll_layers = true, .scroll_layers = (mask)
#define SCROLL(n, d) .has_scroll_scale = true, .scroll_scale = {(n), (d)}
#define POINTER(n, d) .has_pointer_scale = true, .pointer_scale = {(n), (d)}
#define APPLY(...) ((rokibo_trackball_ApplyRequest){__VA_ARGS__})

static void run_apply(void) {
    Response resp;
    const rokibo_trackball_Info *info = &resp.response_type.info;

    zmk_trackball_scroll_settings_discard(scroll);
    zmk_trackball_scroll_settings_discard(pointer);

    EXPECT(apply_ok(APPLY(LAYERS(2), SCROLL(4, 2), POINTER(150, 100)), &resp) &&
               info->api_version == 2 && info->config.pointer_scale.numerator == 3 &&
               info->config.pointer_scale.denominator == 2 && stores(2, 2, 1, 3, 2),
           "apply reduces the ratios and stores every value");
    const uint32_t revision = get_info().revision;

    int writes = fake_settings_write_count();
    EXPECT(apply_ok(APPLY(SCROLL(5, 1), POINTER(3, 2)), &resp) && info->revision != revision &&
               fake_settings_write_count() == writes + 1,
           "apply writes only the changed record");
    EXPECT(apply_ok(APPLY(SCROLL(5, 1)), &resp) && stores(2, 5, 1, 3, 2),
           "apply keeps the values it was not given");
    EXPECT(apply_ok(APPLY(LAYERS(0)), &resp) && stores(0, 5, 1, 3, 2),
           "apply can turn scrolling off");
    EXPECT(apply_ok(APPLY(LAYERS(2), SCROLL(2, 1)), &resp) && info->revision == revision,
           "the revision depends only on the values");

    writes = fake_settings_write_count();
    EXPECT(apply_ok(APPLY(LAYERS(2), SCROLL(2, 1), POINTER(3, 2)), &resp) &&
               apply_ok(APPLY(), &resp) && fake_settings_write_count() == writes,
           "apply does not write unchanged values");

    const rokibo_trackball_ErrorCode invalid =
        rokibo_trackball_ErrorCode_ERROR_CODE_INVALID_ARGUMENT;
    EXPECT(apply_fails(APPLY(LAYERS(BIT(5)), SCROLL(7, 1)), invalid) &&
               apply_fails(APPLY(LAYERS(1), POINTER(0, 1)), invalid) &&
               apply_fails(APPLY(LAYERS(1), POINTER(1, 0)), invalid) &&
               apply_fails(APPLY(LAYERS(1), SCROLL(65536, 1)), invalid) &&
               apply_fails(APPLY(LAYERS(1), SCROLL(1, 10001)), invalid) && holds(2, 2, 1, 3, 2) &&
               fake_settings_write_count() == writes,
           "one invalid value rejects the whole request");
    EXPECT(apply_ok(APPLY(SCROLL(65535, 1), POINTER(1, 10000)), &resp) &&
               apply_ok(APPLY(SCROLL(2, 1), POINTER(3, 2)), &resp),
           "apply accepts the largest and smallest ratios");

    EXPECT(apply_fails(
               APPLY(LAYERS(1), .has_expected_revision = true, .expected_revision = revision + 1),
               rokibo_trackball_ErrorCode_ERROR_CODE_CONFLICT) &&
               holds(2, 2, 1, 3, 2),
           "apply rejects an outdated revision");
    EXPECT(apply_ok(APPLY(LAYERS(1), .has_expected_revision = true, .expected_revision = revision),
                    &resp) &&
               apply_ok(APPLY(LAYERS(2)), &resp),
           "apply accepts the current revision");

    zmk_input_processor_runtime_set_scaling(pointer, 9, 1,
                                            ZMK_INPUT_PROCESSOR_RUNTIME_WRITE_MODE_MEMORY);
    EXPECT(
        get_info().unsaved &&
            apply_fails(APPLY(LAYERS(1)), rokibo_trackball_ErrorCode_ERROR_CODE_UNSAVED_CHANGES) &&
            holds(2, 2, 1, 9, 1),
        "apply leaves changes staged by another request alone");
    const Request discard = {.which_request_type = rokibo_trackball_Request_discard_tag};
    EXPECT(call(&discard, &resp) && !info->unsaved && holds(2, 2, 1, 3, 2),
           "discard covers the pointer scale");

    zmk_input_processor_runtime_set_scaling(pointer, 9, 1,
                                            ZMK_INPUT_PROCESSOR_RUNTIME_WRITE_MODE_PERSIST);
    EXPECT(apply_ok(APPLY(LAYERS(1)), &resp) && stores(1, 2, 1, 9, 1),
           "apply finishes a scheduled save first");

    const rokibo_trackball_ErrorCode storage = rokibo_trackball_ErrorCode_ERROR_CODE_STORAGE_FAILED;
    zmk_input_processor_runtime_set_scaling(pointer, 8, 1,
                                            ZMK_INPUT_PROCESSOR_RUNTIME_WRITE_MODE_PERSIST);
    fake_settings_fail_writes(0, 1);
    EXPECT(apply_fails(APPLY(LAYERS(2)), storage) && get_info().unsaved && holds(1, 2, 1, 8, 1) &&
               call(&discard, &resp) && holds(1, 2, 1, 9, 1),
           "apply stops if the scheduled save fails");

    const uint32_t before = get_info().revision;
    zmk_input_processor_runtime_set_scaling(scroll, 20, 1,
                                            ZMK_INPUT_PROCESSOR_RUNTIME_WRITE_MODE_TEMPORARY);
    EXPECT(!get_info().unsaved && get_info().revision == before && holds(1, 2, 1, 9, 1) &&
               apply_ok(APPLY(LAYERS(2)), &resp) && stores(2, 2, 1, 9, 1),
           "a temporary scale is neither reported nor stored");

    fake_settings_fail_writes(0, 1);
    EXPECT(apply_fails(APPLY(LAYERS(1), SCROLL(7, 1), POINTER(7, 1)), storage) &&
               !get_info().unsaved && !custom_setting_unsaved("scroll") && holds(2, 2, 1, 9, 1) &&
               stores(2, 2, 1, 9, 1),
           "a failed write restores the old values");
    fake_settings_fail_writes(1, 1);
    EXPECT(apply_fails(APPLY(LAYERS(1), SCROLL(7, 1), POINTER(7, 1)), storage) &&
               !get_info().unsaved && holds(2, 2, 1, 9, 1) && stores(2, 2, 1, 9, 1),
           "a failed second write also restores the first record");
    fake_settings_fail_writes(1, 2);
    EXPECT(apply_fails(APPLY(LAYERS(1), SCROLL(7, 1), POINTER(7, 1)),
                       rokibo_trackball_ErrorCode_ERROR_CODE_STATE_UNKNOWN) &&
               holds(1, 7, 1, 9, 1) && stores(1, 7, 1, 9, 1),
           "apply reports when it cannot restore the first record");

    zmk_trackball_scroll_layers_set(scroll, 2);
    fake_settings_fail_writes(0, 1);
    const Request save = {.which_request_type = rokibo_trackball_Request_save_tag};
    EXPECT(call(&save, &resp) && resp.which_response_type == rokibo_trackball_Response_error_tag &&
               resp.response_type.error.code == storage && get_info().unsaved &&
               holds(2, 7, 1, 9, 1) && call(&discard, &resp) && holds(1, 7, 1, 9, 1),
           "changes can be discarded after a failed save");
}

static void run_rip_lock(void) {
    const cormoran_rip_Request write = {.which_request_type =
                                            cormoran_rip_Request_set_scale_multiplier_tag,
                                        .request_type.set_scale_multiplier = {
                                            .id = zmk_input_processor_runtime_get_id(pointer),
                                            .value = 5,
                                            .write_mode = cormoran_rip_WriteMode_WRITE_MODE_MEMORY,
                                        }};
    const cormoran_rip_Request discard = {.which_request_type =
                                              cormoran_rip_Request_discard_all_settings_tag};
    const cormoran_rip_Request read = {.which_request_type =
                                           cormoran_rip_Request_get_layer_info_tag};

    EXPECT(call_rip(write) == cormoran_rip_ErrorCode_ERROR_CODE_LOCKED &&
               call_rip(discard) == cormoran_rip_ErrorCode_ERROR_CODE_LOCKED &&
               holds(2, 1, 1, 1, 1) && call_rip(read) == -1,
           "the older RPC can read but not change a locked keyboard");
    EXPECT(zmk_custom_setting_find("cormoran_rip", "mouse")->write_permission ==
               ZMK_CUSTOM_SETTING_PERMISSION_SECURE,
           "the generic settings RPC needs an unlocked keyboard too");
    zmk_studio_core_unlock();
    EXPECT(call_rip(write) == -1 && holds(2, 1, 1, 5, 1) && call_rip(discard) == -1 &&
               holds(2, 1, 1, 1, 1),
           "the older RPC still works once unlocked");
}

static void run_reset(void) {
    /* Start from stored values that differ from the defaults, with a save scheduled. */
    Response resp;
    EXPECT(apply_ok(APPLY(LAYERS(1), SCROLL(7, 1), POINTER(9, 1)), &resp),
           "the settings differ before the reset");
    zmk_input_processor_runtime_set_scaling(scroll, 8, 1,
                                            ZMK_INPUT_PROCESSOR_RUNTIME_WRITE_MODE_PERSIST);
    int failures = 0;
    ZMK_RPC_SUBSYSTEM_SETTINGS_RESET_FOREACH(subsystem) { failures += subsystem->callback() < 0; }
    EXPECT(failures == 0 && !get_info().unsaved && holds(2, 1, 1, 1, 1),
           "a settings reset takes effect without another request");
    EXPECT(zmk_trackball_settings_flush(scroll) == 0 && stores(2, 1, 1, 1, 1),
           "the scheduled save does not bring the old values back");
}

static int on_initialized(const zmk_event_t *event) {
    static bool done;
    if (done) {
        return ZMK_EV_EVENT_BUBBLE;
    }
    done = true;
    EXPECT(fake_settings_init() == 0, "the test storage is ready");
    EXPECT(get_info().api_version == 2 &&
               apply_fails(APPLY(LAYERS(1)), rokibo_trackball_ErrorCode_ERROR_CODE_LOCKED) &&
               holds(2, 1, 1, 1, 1),
           "a locked keyboard can be read but not changed");
    run_rip_lock();
    run();
    run_apply();
    run_reset();
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(rokibo_trackball_rpc_test, on_initialized);
ZMK_SUBSCRIPTION(rokibo_trackball_rpc_test, zmk_custom_settings_initialized);
