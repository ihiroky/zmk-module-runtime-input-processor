/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

/* Test only: keeps settings in RAM. */
int fake_settings_init(void);

/* Lets `after` writes succeed, then fails the next `count`. */
void fake_settings_fail_writes(int after, int count);

/* Number of writes so far, including failed ones. */
int fake_settings_write_count(void);
