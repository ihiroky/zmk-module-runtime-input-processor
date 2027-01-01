/*
 * Copyright (c) 2026 ihiroky
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/device.h>

struct zmk_trackball_scale {
    uint32_t multiplier;
    uint32_t divisor;
};

/* These settings belong to the runtime processors linked by the scroll converter. */
uint32_t zmk_trackball_scroll_layers(const struct device *dev, bool defaults);
/* Saved or staged scale, without temporary changes. */
struct zmk_trackball_scale zmk_trackball_scale_get(const struct device *dev, bool defaults);
/* Whether the keymap has every layer in the mask. */
bool zmk_trackball_scroll_layers_valid(uint32_t layers);
int zmk_trackball_scroll_layers_set(const struct device *dev, uint32_t layers);
int zmk_trackball_scroll_settings_save(const struct device *dev);
int zmk_trackball_scroll_settings_discard(const struct device *dev);

/* Whether the processor holds changes that are neither stored nor about to be. */
bool zmk_trackball_settings_unsaved(const struct device *dev);

/* Runs a scheduled save now. */
int zmk_trackball_settings_flush(const struct device *dev);

/*
 * Changes and stores the given values; NULL keeps the current one. Restores the
 * old values if they cannot be stored. Call it without unsaved changes, as the
 * whole record is written.
 */
int zmk_trackball_settings_store(const struct device *dev, const uint32_t *scroll_layers,
                                 const struct zmk_trackball_scale *scale);
