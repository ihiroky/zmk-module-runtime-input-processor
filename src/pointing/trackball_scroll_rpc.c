/*
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Studio RPC for the scroll layers stored by the runtime input processor.
 */

#include <errno.h>
#include <stdio.h>

#include <pb_decode.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <cormoran/zmk/custom_settings.h>
#include <zmk/pointing/trackball_scroll.h>
#include <rokibo/trackball/trackball.pb.h>
#include <zmk/keymap.h>
#include <zmk/studio/core.h>
#include <zmk/studio/custom.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

BUILD_ASSERT(rokibo_trackball_Request_size <=
                 CONFIG_ZMK_STUDIO_RPC_CUSTOM_SUBSYSTEM_REQUEST_PAYLOAD_MAX_BYTES,
             "The largest request must fit the Studio custom request payload");

#define DT_DRV_COMPAT rokibo_input_processor_trackball

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1,
             "The Rokibo Studio RPC addresses one trackball scroll processor");

static const struct device *const settings_processor =
    DEVICE_DT_GET(DT_INST_PHANDLE(0, settings_processor));

static bool trackball_handle_request(const zmk_custom_CallRequest *raw_request,
                                     pb_callback_t *encode_response);

// Reading is allowed while Studio is locked; changes require an unlocked session.
static struct zmk_rpc_custom_subsystem_meta trackball_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS(),
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};

ZMK_RPC_CUSTOM_SUBSYSTEM(rokibo__trackball, &trackball_meta, trackball_handle_request);

ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER(rokibo__trackball, rokibo_trackball_Response);

static rokibo_trackball_Config config_for_rpc(bool defaults) {
    return (rokibo_trackball_Config){
        .scroll_layers = zmk_trackball_scroll_layers(settings_processor, defaults),
        .scroll_tick = DT_INST_PROP(0, scroll_tick),
        .invert_scroll_x = DT_INST_PROP(0, invert_scroll_x),
    };
}

static int handle_get_info(rokibo_trackball_Response *resp) {
    resp->which_response_type = rokibo_trackball_Response_info_tag;
    resp->response_type.info = (rokibo_trackball_Info){
        .has_config = true,
        .config = config_for_rpc(false),
        .has_defaults = true,
        .defaults = config_for_rpc(true),
        .unsaved = zmk_trackball_scroll_layers_unsaved(settings_processor),
        .layer_count = ZMK_KEYMAP_LAYERS_LEN,
    };
    return 0;
}

static int handle_set_config(const rokibo_trackball_SetConfigRequest *req,
                             rokibo_trackball_Response *resp) {
    if (!req->has_config) {
        return -EINVAL;
    }

    /* Older Studio clients still send the fixed fields in SetConfig. */
    int ret = zmk_trackball_scroll_layers_set(settings_processor, req->config.scroll_layers);
    return ret < 0 ? ret : handle_get_info(resp);
}

static int handle_scope(bool save, rokibo_trackball_Response *resp) {
    if (zmk_trackball_scroll_layers_unsaved(settings_processor)) {
        int ret = save ? zmk_trackball_scroll_settings_save(settings_processor)
                       : zmk_trackball_scroll_settings_discard(settings_processor);
        if (ret < 0) {
            return ret;
        }
    }
    return handle_get_info(resp);
}

static void set_error(rokibo_trackball_Response *resp, const char *message) {
    resp->which_response_type = rokibo_trackball_Response_error_tag;
    snprintf(resp->response_type.error.message, sizeof(resp->response_type.error.message), "%s",
             message);
}

static bool trackball_handle_request(const zmk_custom_CallRequest *raw_request,
                                     pb_callback_t *encode_response) {
    rokibo_trackball_Response *resp =
        ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER_ALLOCATE(rokibo__trackball, encode_response);

    rokibo_trackball_Request req = rokibo_trackball_Request_init_zero;
    pb_istream_t stream =
        pb_istream_from_buffer(raw_request->payload.bytes, raw_request->payload.size);
    if (!pb_decode(&stream, rokibo_trackball_Request_fields, &req)) {
        LOG_WRN("Failed to decode trackball request: %s", PB_GET_ERROR(&stream));
        set_error(resp, "Failed to decode request");
        return true;
    }

    if (req.which_request_type != rokibo_trackball_Request_get_info_tag &&
        zmk_studio_core_get_lock_state() != ZMK_STUDIO_CORE_LOCK_STATE_UNLOCKED) {
        set_error(resp, "Studio must be unlocked to change trackball settings");
        return true;
    }

    // Writes raise a custom-settings notification; this response already reports the change.
    zmk_custom_settings_notify_suppress_begin();

    int ret;
    switch (req.which_request_type) {
    case rokibo_trackball_Request_get_info_tag:
        ret = handle_get_info(resp);
        break;
    case rokibo_trackball_Request_set_config_tag:
        ret = handle_set_config(&req.request_type.set_config, resp);
        break;
    case rokibo_trackball_Request_save_tag:
        ret = handle_scope(true, resp);
        break;
    case rokibo_trackball_Request_discard_tag:
        ret = handle_scope(false, resp);
        break;
    default:
        ret = -ENOTSUP;
        break;
    }

    zmk_custom_settings_notify_suppress_end();

    if (ret < 0) {
        LOG_WRN("Trackball request %d failed: %d", req.which_request_type, ret);
        set_error(resp, ret == -EINVAL    ? "Invalid trackball settings"
                        : ret == -ENOTSUP ? "Unsupported request"
                                          : "Failed to process request");
    }
    return true;
}
