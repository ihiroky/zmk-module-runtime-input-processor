/*
 * Copyright (c) 2026 ihiroky
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/device.h>

/* These settings belong to the runtime processor linked by the scroll converter. */
uint32_t zmk_trackball_scroll_layers(const struct device *dev, bool defaults);
int zmk_trackball_scroll_layers_set(const struct device *dev, uint32_t layers);
bool zmk_trackball_scroll_layers_unsaved(const struct device *dev);
int zmk_trackball_scroll_settings_save(const struct device *dev);
int zmk_trackball_scroll_settings_discard(const struct device *dev);
