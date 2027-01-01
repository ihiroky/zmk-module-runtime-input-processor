/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "fake_settings.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/settings/settings.h>
#include <zephyr/sys/util.h>

#include <cormoran/zmk/custom_settings.h>

/* --- Minimal fake in-RAM settings backend -------------------------------
 * ZMK main() normally calls settings_subsys_init() + settings_load() after
 * every SYS_INIT level has run, so this SYS_INIT-driven test cannot rely on
 * a real (flash-backed) settings store existing yet. Register a fake one
 * ourselves instead, exactly like zmk-feature-custom-settings' own
 * src/test/custom_settings_test.c does. */
#define FAKE_SETTINGS_STORAGE_CAPACITY 4

struct fake_settings_record {
    bool present;
    char name[SETTINGS_MAX_NAME_LEN];
    uint8_t data[CONFIG_ZMK_CUSTOM_SETTINGS_VALUE_MAX_SIZE];
    size_t len;
};

static struct fake_settings_record fake_settings_storage[FAKE_SETTINGS_STORAGE_CAPACITY];

static int writes_to_failure;
static int failure_count;
static int write_count;

void fake_settings_fail_writes(int after, int count) {
    writes_to_failure = after + count;
    failure_count = count;
}

int fake_settings_write_count(void) { return write_count; }

static struct fake_settings_record *fake_settings_find_record(const char *name) {
    for (size_t i = 0; i < ARRAY_SIZE(fake_settings_storage); i++) {
        if (fake_settings_storage[i].present &&
            strncmp(fake_settings_storage[i].name, name, sizeof(fake_settings_storage[i].name)) ==
                0) {
            return &fake_settings_storage[i];
        }
    }
    return NULL;
}

static ssize_t fake_settings_read_cb(void *cb_arg, void *data, size_t len) {
    const struct fake_settings_record *record = cb_arg;
    size_t read_len = MIN(record->len, len);
    memcpy(data, record->data, read_len);
    return read_len;
}

static int fake_settings_load(struct settings_store *cs, const struct settings_load_arg *arg) {
    ARG_UNUSED(cs);

    int first_error = 0;
    for (size_t i = 0; i < ARRAY_SIZE(fake_settings_storage); i++) {
        struct fake_settings_record *record = &fake_settings_storage[i];
        if (!record->present) {
            continue;
        }
        int ret = settings_call_set_handler(record->name, record->len, fake_settings_read_cb,
                                            record, arg);
        if (ret < 0 && first_error == 0) {
            first_error = ret;
        }
    }
    return first_error;
}

static int fake_settings_save(struct settings_store *cs, const char *name, const char *value,
                              size_t val_len) {
    ARG_UNUSED(cs);

    write_count++;
    if (writes_to_failure > 0 && --writes_to_failure < failure_count) {
        if (writes_to_failure == 0) {
            failure_count = 0;
        }
        return -EIO;
    }

    struct fake_settings_record *record = fake_settings_find_record(name);
    if (value == NULL) {
        if (record) {
            record->present = false;
        }
        return 0;
    }

    if (val_len > sizeof(record->data)) {
        return -EMSGSIZE;
    }
    if (strlen(name) >= SETTINGS_MAX_NAME_LEN) {
        return -ENAMETOOLONG;
    }

    if (!record) {
        for (size_t i = 0; i < ARRAY_SIZE(fake_settings_storage); i++) {
            if (!fake_settings_storage[i].present) {
                record = &fake_settings_storage[i];
                break;
            }
        }
    }
    if (!record) {
        return -ENOMEM;
    }

    record->present = true;
    strcpy(record->name, name);
    memcpy(record->data, value, val_len);
    record->len = val_len;
    return 0;
}

static const struct settings_store_itf fake_settings_itf = {
    .csi_load = fake_settings_load,
    .csi_save = fake_settings_save,
};

static struct settings_store fake_settings_store = {.cs_itf = &fake_settings_itf};

int fake_settings_init(void) {
    int ret = settings_subsys_init();
    if (ret < 0) {
        return ret;
    }
    settings_src_register(&fake_settings_store);
    settings_dst_register(&fake_settings_store);
    return 0;
}
