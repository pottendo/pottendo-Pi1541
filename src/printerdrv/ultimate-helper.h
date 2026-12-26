/*
 * ultimate-helper.h 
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

 #ifndef ULTIMATE_HELPER_H
#define ULTIMATE_HELPER_H

#include <stddef.h>
#include <stdint.h>

#include "../printer-attr.h"

typedef enum {
    ULTIMATE_MODEL_CBM,
    ULTIMATE_MODEL_EPSON_FX80,
    ULTIMATE_MODEL_IBM_PROPRINTER,
    ULTIMATE_MODEL_IBM_GRAPHICS
} ultimate_model_t;

#ifdef __cplusplus
extern "C" {
#endif

int ultimate_output_begin(const char *path, int pdf, const char *pwg_path,
                          const PrinterAttr *attributes);
int ultimate_output_page(const char *filename, const uint8_t *png,
                         size_t png_size, const uint8_t *bitmap,
                         const uint8_t *palette);
void ultimate_output_mark_failed(void);
int ultimate_output_finish(void);

#ifdef __cplusplus
}
#endif

#endif
