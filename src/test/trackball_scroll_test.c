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
#include <zephyr/sys/iterable_sections.h>

#include <cormoran/zmk/custom_settings.h>
#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zmk/keymap.h>
#include <zmk/pointing/input_processor_runtime.h>
#include <zmk/pointing/trackball_scroll.h>
#include <rokibo/trackball/trackball.pb.h>
#include <zmk/event_manager.h>
#include <zmk/studio/custom.h>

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

static bool call(const Request *request, Response *response) {
    const struct zmk_rpc_custom_subsystem *found = NULL;
    STRUCT_SECTION_FOREACH(zmk_rpc_custom_subsystem, subsystem) {
        if (strcmp(subsystem->identifier, "rokibo__trackball") == 0) {
            found = subsystem;
        }
    }
    if (!found) {
        return false;
    }

    zmk_custom_CallRequest raw = zmk_custom_CallRequest_init_zero;
    pb_ostream_t out = pb_ostream_from_buffer(raw.payload.bytes, sizeof(raw.payload.bytes));
    if (!pb_encode(&out, rokibo_trackball_Request_fields, request)) {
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
    *response = (Response)rokibo_trackball_Response_init_zero;
    return pb_decode(&in, zmk_custom_CallResponse_fields, &unwrapped) &&
           pb_decode(&payload, rokibo_trackball_Response_fields, response);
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
    EXPECT(call(&req, &resp) && !info->unsaved, "save commits the combined settings");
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

static int on_initialized(const zmk_event_t *event) {
    run();
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(rokibo_trackball_rpc_test, on_initialized);
ZMK_SUBSCRIPTION(rokibo_trackball_rpc_test, zmk_custom_settings_initialized);
