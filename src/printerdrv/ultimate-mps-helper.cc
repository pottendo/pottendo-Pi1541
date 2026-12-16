#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../printer-attr.h"
#include "ultimate-helper.h"
#include "mps_printer.h"

static MpsPrinter *printer;
static int active;

static int make_output_basename(const char *path, char *base, size_t size)
{
    const char *separator = strrchr(path, '/');
    const char *extension = strrchr(path, '.');
    size_t length = strlen(path);

    if (extension == NULL || (separator != NULL && extension < separator)) {
        extension = path + length;
    }
    length = (size_t)(extension - path);
    if (length == 0 || length >= size) {
        return -1;
    }
    memcpy(base, path, length);
    base[length] = '\0';
    return 0;
}

extern "C" int ultimate_mps_begin(const char *path, int pdf,
                                    const char *pwg_path,
                                    ultimate_model_t model,
                                    const PrinterAttr *attributes)
{
    char basename[192];
    mps_printer_interpreter_t interpreter;
    uint64_t left;
    uint64_t right;
    uint64_t top;
    uint64_t bottom;

    if (path == NULL || attributes == NULL
        || make_output_basename(path, basename, sizeof(basename)) != 0) {
        return -1;
    }

    left = ((uint64_t)attributes->margin_left * 240 + 1270) / 2540;
    right = ((uint64_t)attributes->margin_right * 240 + 1270) / 2540;
    top = ((uint64_t)attributes->margin_top * 216 + 1270) / 2540;
    bottom = ((uint64_t)attributes->margin_bottom * 216 + 1270) / 2540;
    left = left > 32 ? left - 32 : 0;
    right = right > 32 ? right - 32 : 0;
    if (left + right >= 1920 || top + bottom >= 2520) {
        return -1;
    }
    switch (model) {
    case ULTIMATE_MODEL_CBM:
        interpreter = MPS_PRINTER_INTERPRETER_CBM;
        break;
    case ULTIMATE_MODEL_EPSON_FX80:
        interpreter = MPS_PRINTER_INTERPRETER_EPSONFX80;
        break;
    case ULTIMATE_MODEL_IBM_PROPRINTER:
        interpreter = MPS_PRINTER_INTERPRETER_IBMPP;
        break;
    case ULTIMATE_MODEL_IBM_GRAPHICS:
        interpreter = MPS_PRINTER_INTERPRETER_IBMGP;
        break;
    default:
        return -1;
    }

    printer = MpsPrinter::getMpsPrinter();
    if (printer == NULL) {
        return -1;
    }
    if (ultimate_output_begin(path, pdf, pwg_path, attributes) != 0) {
        return -1;
    }

    printer->Reset();
    printer->setFilename(basename);
    printer->setInterpreter(interpreter);
    printer->setTopMargin((uint16_t)top);
    printer->setPrintableHeight((uint16_t)(2520 - top - bottom));
    printer->setLeftRightMargins((uint16_t)left, (uint16_t)right);
    printer->setColorMode(true);
    active = 1;
    return 0;
}

extern "C" int ultimate_mps_feed(const uint8_t *data, size_t size,
                                   unsigned int secondary_address)
{
    if (!active || (size != 0 && data == NULL)) {
        return -1;
    }
    printer->setCharsetVariant(secondary_address == 7 ? 1 : 0);
    while (size != 0) {
        uint32_t chunk = size > UINT32_MAX ? UINT32_MAX : (uint32_t)size;
        printer->Interpreter(data, chunk);
        data += chunk;
        size -= chunk;
    }
    return 0;
}

extern "C" int ultimate_mps_finish(void)
{
    int result;

    if (!active) {
        return 0;
    }
    printer->FormFeed();
    printer->Reset();
    active = 0;
    printer = NULL;
    result = ultimate_output_finish();
    return result;
}

extern "C" int ultimate_printer_save_page(const char *filename,
                                            const uint8_t *buffer,
                                            size_t size,
                                            const uint8_t *bitmap,
                                            const uint8_t *palette)
{
    return ultimate_output_page(filename, buffer, size, bitmap, palette);
}

