/*
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Studio RPC for the trackball settings stored by the runtime input processors.
 */

#include <errno.h>
#include <stdio.h>

#include <pb_decode.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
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

#define API_VERSION 2
#define MAX_NUMERATOR 65535
#define MAX_DENOMINATOR 10000

#define DT_DRV_COMPAT rokibo_input_processor_trackball

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1,
             "The Rokibo Studio RPC addresses one trackball scroll processor");

#if DT_INST_NODE_HAS_PROP(0, pointer_processor)
BUILD_ASSERT(DT_NODE_HAS_COMPAT(DT_INST_PHANDLE(0, pointer_processor),
                                zmk_input_processor_runtime) &&
                 !DT_SAME_NODE(DT_INST_PHANDLE(0, pointer_processor),
                               DT_INST_PHANDLE(0, settings_processor)),
             "pointer-processor must be a runtime input processor other than settings-processor");
#endif

static const struct device *const scroll_processor =
    DEVICE_DT_GET(DT_INST_PHANDLE(0, settings_processor));

/* NULL if the keymap does not link a processor for pointer motion. */
static const struct device *const pointer_processor =
    COND_CODE_1(DT_INST_NODE_HAS_PROP(0, pointer_processor),
                (DEVICE_DT_GET(DT_INST_PHANDLE(0, pointer_processor))), (NULL));

static const struct device *const processors[] = {scroll_processor, pointer_processor};

static bool trackball_handle_request(const zmk_custom_CallRequest *raw_request,
                                     pb_callback_t *encode_response);

// Reading is allowed while Studio is locked; changes require an unlocked session.
static struct zmk_rpc_custom_subsystem_meta trackball_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS(),
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};

ZMK_RPC_CUSTOM_SUBSYSTEM(rokibo__trackball, &trackball_meta, trackball_handle_request);

ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER(rokibo__trackball, rokibo_trackball_Response);

static rokibo_trackball_Ratio ratio_for_rpc(const struct device *dev, bool defaults) {
    struct zmk_trackball_scale scale = zmk_trackball_scale_get(dev, defaults);
    return (rokibo_trackball_Ratio){.numerator = scale.multiplier, .denominator = scale.divisor};
}

static rokibo_trackball_Config config_for_rpc(bool defaults) {
    rokibo_trackball_Config config = {
        .scroll_layers = zmk_trackball_scroll_layers(scroll_processor, defaults),
        .scroll_tick = DT_INST_PROP(0, scroll_tick),
        .invert_scroll_x = DT_INST_PROP(0, invert_scroll_x),
        .has_scroll_scale = true,
        .scroll_scale = ratio_for_rpc(scroll_processor, defaults),
    };
    if (pointer_processor) {
        config.has_pointer_scale = true;
        config.pointer_scale = ratio_for_rpc(pointer_processor, defaults);
    }
    return config;
}

/* Derived from the values, so it stays valid across restarts. */
static uint32_t config_revision(const rokibo_trackball_Config *config) {
    uint32_t values[] = {
        sys_cpu_to_le32(config->scroll_layers),
        sys_cpu_to_le32(config->scroll_scale.numerator),
        sys_cpu_to_le32(config->scroll_scale.denominator),
        sys_cpu_to_le32(config->pointer_scale.numerator),
        sys_cpu_to_le32(config->pointer_scale.denominator),
    };
    return crc32_ieee((const uint8_t *)values, sizeof(values));
}

static bool has_unsaved_changes(void) {
    for (size_t i = 0; i < ARRAY_SIZE(processors); i++) {
        if (processors[i] && zmk_trackball_settings_unsaved(processors[i])) {
            return true;
        }
    }
    return false;
}

static void set_info(rokibo_trackball_Response *resp) {
    const rokibo_trackball_Config config = config_for_rpc(false);
    resp->which_response_type = rokibo_trackball_Response_info_tag;
    resp->response_type.info = (rokibo_trackball_Info){
        .has_config = true,
        .config = config,
        .has_defaults = true,
        .defaults = config_for_rpc(true),
        .unsaved = has_unsaved_changes(),
        .layer_count = ZMK_KEYMAP_LAYERS_LEN,
        .api_version = API_VERSION,
        .revision = config_revision(&config),
    };
}

static void set_error(rokibo_trackball_Response *resp, rokibo_trackball_ErrorCode code,
                      const char *message) {
    LOG_WRN("Trackball request failed: %s", message);
    resp->which_response_type = rokibo_trackball_Response_error_tag;
    resp->response_type.error =
        (rokibo_trackball_ErrorResponse)rokibo_trackball_ErrorResponse_init_zero;
    resp->response_type.error.code = code;
    snprintf(resp->response_type.error.message, sizeof(resp->response_type.error.message), "%s",
             message);
}

static void handle_set_config(const rokibo_trackball_SetConfigRequest *req,
                              rokibo_trackball_Response *resp) {
    /* Clients without Apply still send the fixed fields in SetConfig. */
    if (!req->has_config ||
        zmk_trackball_scroll_layers_set(scroll_processor, req->config.scroll_layers) < 0) {
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_INVALID_ARGUMENT,
                  "Invalid trackball settings");
        return;
    }
    set_info(resp);
}

static void handle_scope(bool save, rokibo_trackball_Response *resp) {
    for (size_t i = 0; i < ARRAY_SIZE(processors); i++) {
        if (!processors[i] || !zmk_trackball_settings_unsaved(processors[i])) {
            continue;
        }
        int ret = save ? zmk_trackball_scroll_settings_save(processors[i])
                       : zmk_trackball_scroll_settings_discard(processors[i]);
        if (ret < 0) {
            set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_STORAGE_FAILED,
                      "Failed to store trackball settings");
            return;
        }
    }
    set_info(resp);
}

static bool reduce_ratio(const rokibo_trackball_Ratio *ratio, struct zmk_trackball_scale *scale) {
    if (ratio->numerator == 0 || ratio->numerator > MAX_NUMERATOR || ratio->denominator == 0 ||
        ratio->denominator > MAX_DENOMINATOR) {
        return false;
    }
    uint32_t a = ratio->numerator;
    uint32_t b = ratio->denominator;
    while (b != 0) {
        uint32_t remainder = a % b;
        a = b;
        b = remainder;
    }
    *scale = (struct zmk_trackball_scale){ratio->numerator / a, ratio->denominator / a};
    return true;
}

static void handle_apply(const rokibo_trackball_ApplyRequest *req,
                         rokibo_trackball_Response *resp) {
    struct zmk_trackball_scale pointer_scale;
    struct zmk_trackball_scale scroll_scale;

    if (req->has_pointer_scale && !pointer_processor) {
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_UNSUPPORTED,
                  "The firmware has no pointer scale");
        return;
    }
    if ((req->has_scroll_layers && !zmk_trackball_scroll_layers_valid(req->scroll_layers)) ||
        (req->has_pointer_scale && !reduce_ratio(&req->pointer_scale, &pointer_scale)) ||
        (req->has_scroll_scale && !reduce_ratio(&req->scroll_scale, &scroll_scale))) {
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_INVALID_ARGUMENT,
                  "Invalid trackball settings");
        return;
    }

    /* Another client may have a save scheduled. Finish it, so that it is neither lost nor
     * mistaken for an unsaved change. */
    for (size_t i = 0; i < ARRAY_SIZE(processors); i++) {
        if (processors[i] && zmk_trackball_settings_flush(processors[i]) < 0) {
            set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_STORAGE_FAILED,
                      "Failed to store earlier changes");
            return;
        }
    }
    if (has_unsaved_changes()) {
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_UNSAVED_CHANGES,
                  "Save or discard the unsaved changes first");
        return;
    }

    const rokibo_trackball_Config old = config_for_rpc(false);
    if (req->has_expected_revision && req->expected_revision != config_revision(&old)) {
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_CONFLICT,
                  "The settings changed since they were read");
        return;
    }

    /* The settings span two records. If the second one fails, restore the first. */
    int ret = zmk_trackball_settings_store(scroll_processor,
                                           req->has_scroll_layers ? &req->scroll_layers : NULL,
                                           req->has_scroll_scale ? &scroll_scale : NULL);
    if (ret == 0 && req->has_pointer_scale) {
        ret = zmk_trackball_settings_store(pointer_processor, NULL, &pointer_scale);
        const struct zmk_trackball_scale old_scroll_scale = {old.scroll_scale.numerator,
                                                             old.scroll_scale.denominator};
        if (ret < 0 && zmk_trackball_settings_store(
                           scroll_processor, req->has_scroll_layers ? &old.scroll_layers : NULL,
                           req->has_scroll_scale ? &old_scroll_scale : NULL) < 0) {
            set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_STATE_UNKNOWN,
                      "Only some settings were stored");
            return;
        }
    }
    if (ret < 0) {
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_STORAGE_FAILED,
                  "Failed to store trackball settings");
        return;
    }
    set_info(resp);
}

static bool trackball_handle_request(const zmk_custom_CallRequest *raw_request,
                                     pb_callback_t *encode_response) {
    rokibo_trackball_Response *resp =
        ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER_ALLOCATE(rokibo__trackball, encode_response);

    rokibo_trackball_Request req = rokibo_trackball_Request_init_zero;
    pb_istream_t stream =
        pb_istream_from_buffer(raw_request->payload.bytes, raw_request->payload.size);
    if (!pb_decode(&stream, rokibo_trackball_Request_fields, &req)) {
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_INVALID_ARGUMENT,
                  "Failed to decode request");
        return true;
    }

    if (req.which_request_type != rokibo_trackball_Request_get_info_tag &&
        zmk_studio_core_get_lock_state() != ZMK_STUDIO_CORE_LOCK_STATE_UNLOCKED) {
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_LOCKED,
                  "Studio must be unlocked to change trackball settings");
        return true;
    }

    // Writes raise a custom-settings notification; this response already reports the change.
    zmk_custom_settings_notify_suppress_begin();

    switch (req.which_request_type) {
    case rokibo_trackball_Request_get_info_tag:
        set_info(resp);
        break;
    case rokibo_trackball_Request_set_config_tag:
        handle_set_config(&req.request_type.set_config, resp);
        break;
    case rokibo_trackball_Request_save_tag:
        handle_scope(true, resp);
        break;
    case rokibo_trackball_Request_discard_tag:
        handle_scope(false, resp);
        break;
    case rokibo_trackball_Request_apply_tag:
        handle_apply(&req.request_type.apply, resp);
        break;
    default:
        set_error(resp, rokibo_trackball_ErrorCode_ERROR_CODE_UNSUPPORTED, "Unsupported request");
        break;
    }

    zmk_custom_settings_notify_suppress_end();
    return true;
}
