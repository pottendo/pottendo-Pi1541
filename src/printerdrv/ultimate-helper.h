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
