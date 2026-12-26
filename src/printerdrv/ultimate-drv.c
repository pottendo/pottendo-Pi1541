/*
 * ultimate-drv.c
 *
 * This file is part of pottendo-Pi1541
 * See README for copyright notice.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA
 * 02111-1307  USA.
 * 
 * This code has been vibe-coded using GPT-6 Luna, prompted by pottendo
 */

 #include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../printer-attr.h"
#include "ultimate-helper.h"
#include "vice-helper.h"

extern const unsigned char *prBuffer4vicedrv;
extern size_t bufferlen;

int ultimate_mps_begin(const char *path, int pdf,
                       const char *pwg_path,
                       ultimate_model_t model,
                       const PrinterAttr *attributes);
int ultimate_mps_feed(const uint8_t *data, size_t size,
                      unsigned int secondary_address);
int ultimate_mps_finish(void);

static char *session_path;
static char *session_pwg_path;
static int session_pdf;
static int session_active;
static ultimate_model_t session_model;
static PrinterAttr session_attributes;

static char *duplicate_string(const char *value)
{
    size_t length = strlen(value) + 1;
    char *copy = malloc(length);

    if (copy != NULL) {
        memcpy(copy, value, length);
    }
    return copy;
}

static int same_attributes(const PrinterAttr *left,
                           const PrinterAttr *right)
{
    return left->dpi_x == right->dpi_x
        && left->dpi_y == right->dpi_y
        && left->margin_top == right->margin_top
        && left->margin_left == right->margin_left
        && left->margin_right == right->margin_right
        && left->margin_bottom == right->margin_bottom;
}

int ultimatepr_finish(void)
{
    int result;

    if (!session_active) {
        return EXIT_SUCCESS;
    }
    result = ultimate_mps_finish();
    free(session_path);
    free(session_pwg_path);
    session_path = NULL;
    session_pwg_path = NULL;
    session_active = 0;
    session_pdf = 0;
    session_model = ULTIMATE_MODEL_CBM;
    memset(&session_attributes, 0, sizeof(session_attributes));
    return result == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

int ultimatepr_main(int argc, char **argv, PrinterAttr *attributes)
{
    const char *path = NULL;
    const char *pwg_path = NULL;
    unsigned int secondary_address = 0;
    unsigned long parsed_secondary;
    char *end;
    int pdf = 0;
    ultimate_model_t model = ULTIMATE_MODEL_CBM;
    int arg;

    if (attributes == NULL) {
        DEBUG_LOG("%s: Ultimate printer attributes are required.", __FUNCTION__);
        return EXIT_FAILURE;
    }

    for (arg = 1; arg < argc; arg++) {
        if ((strcmp(argv[arg], "--png") == 0
             || strcmp(argv[arg], "--pdf") == 0)
            && arg + 1 < argc) {
            pdf = strcmp(argv[arg], "--pdf") == 0;
            path = argv[++arg];
        } else if (strcmp(argv[arg], "--secaddr") == 0
                   && arg + 1 < argc) {
            errno = 0;
            parsed_secondary = strtoul(argv[++arg], &end, 10);
            if (argv[arg][0] < '0' || argv[arg][0] > '9'
                || *end != '\0' || errno == ERANGE
                || parsed_secondary > 15) {
                DEBUG_LOG("%s: Invalid Ultimate printer secondary address '%s'.", __FUNCTION__,
                          argv[arg]);
                return EXIT_FAILURE;
            }
            secondary_address = (unsigned int)parsed_secondary;
        } else if (strcmp(argv[arg], "--model") == 0
                   && arg + 1 < argc) {
            const char *name = argv[++arg];
            if (strcmp(name, "cbm") == 0) {
                model = ULTIMATE_MODEL_CBM;
            } else if (strcmp(name, "epsonfx80") == 0) {
                model = ULTIMATE_MODEL_EPSON_FX80;
            } else if (strcmp(name, "ibmpp") == 0) {
                model = ULTIMATE_MODEL_IBM_PROPRINTER;
            } else if (strcmp(name, "ibmgp") == 0) {
                model = ULTIMATE_MODEL_IBM_GRAPHICS;
            } else {
                DEBUG_LOG("%s: Invalid Ultimate printer model '%s'.", __FUNCTION__, name);
                return EXIT_FAILURE;
            }
        } else if (strcmp(argv[arg], "--pwg") == 0
                   && arg + 1 < argc) {
            pwg_path = argv[++arg];
        } else {
            DEBUG_LOG("%s: Usage: ultimate-drv --png|--pdf path --secaddr 0-15 "
                      "--model cbm|epsonfx80|ibmpp|ibmgp [--pwg path]", __FUNCTION__);
            return EXIT_FAILURE;
        }
    }

    if (path == NULL || path[0] == '\0') {
        DEBUG_LOG("%s: Ultimate printer output path is required.", __FUNCTION__);
        return EXIT_FAILURE;
    }
    if (pwg_path != NULL && (pwg_path[0] == '\0' || !pdf)) {
        DEBUG_LOG("%s: Ultimate PWG output requires a nonempty path and PDF mode.", __FUNCTION__);
        return EXIT_FAILURE;
    }
    if (session_active) {
        if (strcmp(path, session_path) != 0 || pdf != session_pdf
            || model != session_model
            || (pwg_path == NULL) != (session_pwg_path == NULL)
            || (pwg_path != NULL
                && strcmp(pwg_path, session_pwg_path) != 0)
            || !same_attributes(attributes, &session_attributes)) {
            DEBUG_LOG("%s: Ultimate printer settings changed before finishing "
                      "the current output.", __FUNCTION__);
            return EXIT_FAILURE;
        }
    } else {
        session_path = duplicate_string(path);
        if (pwg_path != NULL) {
            session_pwg_path = duplicate_string(pwg_path);
        }
        if (session_path == NULL
            || (pwg_path != NULL && session_pwg_path == NULL)) {
            DEBUG_LOG("%s: Cannot retain Ultimate printer output path.", __FUNCTION__);
            free(session_path);
            free(session_pwg_path);
            session_path = NULL;
            session_pwg_path = NULL;
            return EXIT_FAILURE;
        }
        if (ultimate_mps_begin(path, pdf, pwg_path, model, attributes) != 0) {
            free(session_path);
            free(session_pwg_path);
            session_path = NULL;
            session_pwg_path = NULL;
            return EXIT_FAILURE;
        }
        session_pdf = pdf;
        session_model = model;
        session_attributes = *attributes;
        session_active = 1;
    }

    if (bufferlen != 0 && prBuffer4vicedrv == NULL) {
        DEBUG_LOG("%s: Ultimate printer received a nonempty null input buffer.", __FUNCTION__);
        return EXIT_FAILURE;
    }
    if (ultimate_mps_feed(prBuffer4vicedrv, bufferlen,
                          secondary_address) != 0) {
        DEBUG_LOG("%s: Ultimate MPS printer failed while processing input.", __FUNCTION__);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

