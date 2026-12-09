/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

/* update_check.c's pure parts, host-tested (tests/test_update_check.py). */

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "cJSON.h"

#define UPDATE_URL_MAX 256
#define UPDATE_VERSION_MAX 64

typedef enum {
    UPDATE_NONE,      /* the same version: nothing to do */
    UPDATE_INSTALL,   /* another version, at bin_url */
    UPDATE_BAD,       /* not the update file the device expects */
} update_decision_t;

static inline bool update_is_https(const char *url)
{
    return url && !strncmp(url, "https://", 8) && url[8] && url[8] != '/';
}

/* href resolved against base (the JSON's own https address) into out: an
 * absolute https URL as is, "/path" on base's host, anything else beside the
 * JSON file. False when it doesn't fit or isn't https. */
static inline bool update_resolve(const char *base, const char *href, char *out, size_t cap)
{
    if (!href || !href[0] || strchr(href, ' ') || strchr(href, '"')) return false;
    if (!strncmp(href, "https://", 8)) {
        if (strlen(href) >= cap) return false;
        strcpy(out, href);
        return update_is_https(out);
    }
    if (strstr(href, "://") || !strncmp(href, "//", 2) || !update_is_https(base)) return false;
    const char *host_end = strchr(base + 8, '/');
    size_t keep;
    if (href[0] == '/') {
        keep = host_end ? (size_t)(host_end - base) : strlen(base);
    } else {
        const char *q = strpbrk(base + 8, "?#");
        size_t blen = q ? (size_t)(q - base) : strlen(base);
        const char *slash = NULL;
        for (const char *p = base + 8; p < base + blen; p++) {
            if (*p == '/') slash = p;
        }
        keep = slash ? (size_t)(slash - base) + 1 : blen;
        if (!slash) {
            if (keep + 1 + strlen(href) >= cap) return false;
            memcpy(out, base, keep);
            out[keep] = '/';
            strcpy(out + keep + 1, href);
            return true;
        }
    }
    if (keep + strlen(href) >= cap) return false;
    memcpy(out, base, keep);
    strcpy(out + keep, href);
    return true;
}

/* The JSON body from base -> what to do; the offered version and the
 * image's URL are copied out when there's one. */
static inline update_decision_t update_decide(const char *body, const char *base, const char *running,
                                              char *version, char *bin_url)
{
    version[0] = bin_url[0] = '\0';
    cJSON *root = cJSON_Parse(body);
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItem(root, "version"));
    const char *u = cJSON_GetStringValue(cJSON_GetObjectItem(root, "url"));
    update_decision_t d = UPDATE_BAD;
    if (v && v[0] && strlen(v) < UPDATE_VERSION_MAX && u) {
        strcpy(version, v);
        if (running && !strcmp(v, running)) {
            d = UPDATE_NONE;
        } else if (update_resolve(base, u, bin_url, UPDATE_URL_MAX)) {
            d = UPDATE_INSTALL;
        }
    }
    cJSON_Delete(root);
    return d;
}
