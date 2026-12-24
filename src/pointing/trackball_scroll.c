/*
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Input processor that turns trackball motion into wheel ticks while one of
 * the scroll layers is the highest active layer.
 */

#define DT_DRV_COMPAT rokibo_input_processor_trackball

#include <stdlib.h>

#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/kernel.h>
#include <zmk/keymap.h>

#include <zmk/pointing/trackball_scroll.h>

struct trackball_config {
    const struct device *settings;
    int32_t tick;
    bool invert_x;
};

struct trackball_data {
    int32_t x;
    int32_t y;
    bool scrolling;
    bool awaiting_sync;
};

static int handle_motion(const struct device *dev, struct input_event *event, uint32_t param1,
                         uint32_t param2, struct zmk_input_processor_state *state) {
    const struct trackball_config *config = dev->config;
    struct trackball_data *data = dev->data;

    if (event->type != INPUT_EV_REL || (event->code != INPUT_REL_X && event->code != INPUT_REL_Y)) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    // X and Y arrive separately. Use one mode until the end of each motion report.
    if (!data->awaiting_sync || event->code == INPUT_REL_X) {
        zmk_keymap_layer_id_t layer =
            zmk_keymap_layer_index_to_id(zmk_keymap_highest_layer_active());
        uint32_t layers = zmk_trackball_scroll_layers(config->settings, false);
        bool scrolling = layer < ZMK_KEYMAP_LAYERS_LEN && (layers & BIT(layer)) != 0;
        if (data->scrolling != scrolling) {
            data->x = 0;
            data->y = 0;
            data->scrolling = scrolling;
        }
    }
    data->awaiting_sync = !event->sync;

    if (!data->scrolling) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    if (event->code == INPUT_REL_X) {
        data->x += event->value;
    } else {
        data->y += event->value;
    }
    if (!event->sync) {
        return ZMK_INPUT_PROC_STOP;
    }

    int32_t tick = config->tick;
    if (abs(data->y) > tick) {
        event->code = INPUT_REL_WHEEL;
        event->value = data->y > 0 ? -1 : 1;
    } else if (abs(data->x) > tick) {
        event->code = INPUT_REL_HWHEEL;
        event->value = (data->x > 0) == config->invert_x ? 1 : -1;
    } else {
        return ZMK_INPUT_PROC_STOP;
    }
    data->x = 0;
    data->y = 0;
    return ZMK_INPUT_PROC_CONTINUE;
}

static const struct zmk_input_processor_driver_api trackball_api = {
    .handle_event = handle_motion,
};

#define TRACKBALL_DEFINE(inst)                                                                     \
    BUILD_ASSERT(DT_NODE_HAS_COMPAT(DT_INST_PHANDLE(inst, settings_processor),                     \
                                    zmk_input_processor_runtime) &&                                \
                     DT_NODE_HAS_PROP(DT_INST_PHANDLE(inst, settings_processor), scroll_layers),   \
                 "settings-processor must be a runtime input processor with scroll-layers");       \
    BUILD_ASSERT(DT_INST_PROP(inst, scroll_tick) > 0 &&                                            \
                     DT_INST_PROP(inst, scroll_tick) <= INT16_MAX,                                 \
                 "scroll-tick must be within the positive signed input range");                    \
    static const struct trackball_config config_##inst = {                                         \
        .settings = DEVICE_DT_GET(DT_INST_PHANDLE(inst, settings_processor)),                      \
        .tick = DT_INST_PROP(inst, scroll_tick),                                                   \
        .invert_x = DT_INST_PROP(inst, invert_scroll_x),                                           \
    };                                                                                             \
    static struct trackball_data data_##inst;                                                      \
    DEVICE_DT_INST_DEFINE(inst, NULL, NULL, &data_##inst, &config_##inst, POST_KERNEL,             \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &trackball_api);

DT_INST_FOREACH_STATUS_OKAY(TRACKBALL_DEFINE)
