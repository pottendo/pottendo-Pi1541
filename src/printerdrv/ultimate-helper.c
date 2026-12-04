#include "ultimate-helper.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vice-helper.h"

#define PNG_PAGE_WIDTH 1984
#define PNG_PAGE_HEIGHT 2520
#define PDF_A4_WIDTH 595.276
#define PDF_A4_HEIGHT 841.890

typedef struct png_page_s {
    uint32_t width;
    uint32_t height;
    unsigned int bit_depth;
    const uint8_t *palette;
    size_t palette_size;
    size_t idat_size;
} png_page_t;

typedef struct ultimate_output_s {
    char *path;
    int active;
    int pdf_mode;
    int failed;
    vice_helper_file_t *file;
    size_t page_count;
    long *object_offsets;
    size_t object_capacity;
} ultimate_output_t;

static ultimate_output_t output;

static uint32_t read_be32(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24)
        | ((uint32_t)bytes[1] << 16)
        | ((uint32_t)bytes[2] << 8)
        | (uint32_t)bytes[3];
}

static int write_bytes(vice_helper_file_t *file, const void *data, size_t size)
{
    if (size == 0) {
        return 0;
    }
    return vice_helper_file_write(data, 1, size, file) == size ? 0 : -1;
}

static int parse_png_page(const uint8_t *png, size_t png_size,
                          png_page_t *page)
{
    static const uint8_t signature[] = {
        0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a
    };
    size_t offset = sizeof(signature);
    int have_header = 0;
    int have_end = 0;

    memset(page, 0, sizeof(*page));
    if (png == NULL || png_size < sizeof(signature)
        || memcmp(png, signature, sizeof(signature)) != 0) {
        return -1;
    }

    while (offset <= png_size && png_size - offset >= 12) {
        uint32_t length = read_be32(png + offset);
        const uint8_t *type = png + offset + 4;
        const uint8_t *data = png + offset + 8;

        if ((size_t)length > png_size - offset - 12) {
            return -1;
        }
        if (memcmp(type, "IHDR", 4) == 0) {
            if (have_header || length != 13 || offset != 8) {
                return -1;
            }
            page->width = read_be32(data);
            page->height = read_be32(data + 4);
            page->bit_depth = data[8];
            if (page->width != PNG_PAGE_WIDTH
                || page->height != PNG_PAGE_HEIGHT || data[9] != 3
                || (page->bit_depth != 2 && page->bit_depth != 8)
                || data[10] != 0 || data[11] != 0 || data[12] != 0) {
                return -1;
            }
            have_header = 1;
        } else if (memcmp(type, "PLTE", 4) == 0) {
            if (!have_header || length == 0 || length > 768
                || length % 3 != 0 || page->palette != NULL) {
                return -1;
            }
            page->palette = data;
            page->palette_size = length;
        } else if (memcmp(type, "IDAT", 4) == 0) {
            if (!have_header || page->idat_size > SIZE_MAX - length) {
                return -1;
            }
            page->idat_size += length;
        } else if (memcmp(type, "IEND", 4) == 0) {
            if (length != 0) {
                return -1;
            }
            have_end = 1;
            break;
        }
        offset += (size_t)length + 12;
    }

    if (!have_header || !have_end || page->palette == NULL
        || page->palette_size % 3 != 0 || page->idat_size == 0
        || page->palette_size / 3 < (1u << page->bit_depth)) {
        return -1;
    }
    return 0;
}

static int ensure_pdf_file(void)
{
    if (output.file != NULL) {
        return 0;
    }
    output.file = vice_helper_file_open(output.path, "wb");
    if (output.file == NULL) {
        DEBUG_LOG("Cannot open Ultimate PDF output '%s'.", output.path);
        return -1;
    }
    if (vice_helper_file_write("%PDF-1.4\n%\xe2\xe3\xcf\xd3\n", 1, 15,
                               output.file) != 15) {
        return -1;
    }
    return 0;
}

static int ensure_offset_capacity(size_t required)
{
    long *offsets;
    size_t capacity = output.object_capacity == 0 ? 16
                                                   : output.object_capacity;

    if (required <= output.object_capacity) {
        return 0;
    }
    while (capacity < required) {
        if (capacity > SIZE_MAX / 2 / sizeof(*offsets)) {
            return -1;
        }
        capacity *= 2;
    }
    offsets = realloc(output.object_offsets, capacity * sizeof(*offsets));
    if (offsets == NULL) {
        return -1;
    }
    memset(offsets + output.object_capacity, 0,
           (capacity - output.object_capacity) * sizeof(*offsets));
    output.object_offsets = offsets;
    output.object_capacity = capacity;
    return 0;
}

static int remember_object_offset(unsigned int object_number)
{
    long offset = vice_helper_file_tell(output.file);

    if (offset < 0 || ensure_offset_capacity((size_t)object_number + 1) != 0) {
        return -1;
    }
    output.object_offsets[object_number] = offset;
    return 0;
}

static int write_pdf_image_data(const uint8_t *png, size_t png_size)
{
    size_t offset = 8;

    while (offset <= png_size && png_size - offset >= 12) {
        uint32_t length = read_be32(png + offset);
        const uint8_t *type = png + offset + 4;
        const uint8_t *data = png + offset + 8;

        if ((size_t)length > png_size - offset - 12) {
            return -1;
        }
        if (memcmp(type, "IDAT", 4) == 0
            && write_bytes(output.file, data, length) != 0) {
            return -1;
        }
        if (memcmp(type, "IEND", 4) == 0) {
            return 0;
        }
        offset += (size_t)length + 12;
    }
    return -1;
}

static int write_pdf_page(const uint8_t *png, size_t png_size)
{
    png_page_t page;
    unsigned int page_object;
    unsigned int content_object;
    unsigned int image_object;
    unsigned int palette_entries;
    size_t i;
    char content[128];
    int content_length;

    if (parse_png_page(png, png_size, &page) != 0
        || output.page_count > (UINT_MAX - 5) / 3
        || ensure_pdf_file() != 0) {
        DEBUG_LOG("Invalid PNG page supplied to the Ultimate PDF writer.");
        return -1;
    }
    page_object = 3 + (unsigned int)output.page_count * 3;
    content_object = page_object + 1;
    image_object = page_object + 2;
    palette_entries = (unsigned int)(page.palette_size / 3);

    if (remember_object_offset(page_object) != 0
        || vice_helper_file_printf(
               output.file,
               "%u 0 obj\n<< /Type /Page /Parent 2 0 R "
               "/MediaBox [0 0 %.3f %.3f] "
               "/Resources << /XObject << /Im0 %u 0 R >> >> "
               "/Contents %u 0 R >>\nendobj\n",
               page_object, PDF_A4_WIDTH, PDF_A4_HEIGHT, image_object,
               content_object) < 0) {
        return -1;
    }

    content_length = vice_helper_snprintf(
        content, sizeof(content),
        "q %.3f 0 0 %.3f 0 0 cm /Im0 Do Q\n",
        PDF_A4_WIDTH, PDF_A4_HEIGHT);
    if (content_length < 0 || (size_t)content_length >= sizeof(content)
        || remember_object_offset(content_object) != 0
        || vice_helper_file_printf(output.file,
                                   "%u 0 obj\n<< /Length %d >>\nstream\n",
                                   content_object, content_length) < 0
        || write_bytes(output.file, content, (size_t)content_length) != 0
        || vice_helper_file_puts("endstream\nendobj\n", output.file) == EOF
        || remember_object_offset(image_object) != 0
        || vice_helper_file_printf(
               output.file,
               "%u 0 obj\n<< /Type /XObject /Subtype /Image "
               "/Width %u /Height %u /ColorSpace "
               "[/Indexed /DeviceRGB %u <",
               image_object, page.width, page.height,
               palette_entries - 1) < 0) {
        return -1;
    }
    for (i = 0; i < page.palette_size; i++) {
        if (vice_helper_file_printf(output.file, "%02X",
                                   page.palette[i]) < 0) {
            return -1;
        }
    }
    if (vice_helper_file_printf(
            output.file,
            ">] /BitsPerComponent %u /Filter /FlateDecode "
            "/DecodeParms << /Predictor 15 /Colors 1 "
            "/BitsPerComponent %u /Columns %u >> /Length %lu >>\nstream\n",
            page.bit_depth, page.bit_depth, page.width,
            (unsigned long)page.idat_size) < 0
        || write_pdf_image_data(png, png_size) != 0
        || vice_helper_file_puts("\nendstream\nendobj\n",
                                 output.file) == EOF) {
        return -1;
    }
    output.page_count++;
    return 0;
}

static int write_pdf_trailer(void)
{
    unsigned int object_count;
    unsigned int object;
    long xref_offset;
    size_t i;

    if (output.file == NULL) {
        return 0;
    }
    object_count = 3 + (unsigned int)output.page_count * 3;
    if (remember_object_offset(1) != 0
        || vice_helper_file_puts("1 0 obj\n<< /Type /Catalog /Pages 2 0 R "
                                 ">>\nendobj\n", output.file) == EOF
        || remember_object_offset(2) != 0
        || vice_helper_file_printf(output.file,
                                   "2 0 obj\n<< /Type /Pages /Count %lu "
                                   "/Kids [",
                                   (unsigned long)output.page_count) < 0) {
        return -1;
    }
    for (i = 0; i < output.page_count; i++) {
        if (vice_helper_file_printf(output.file, "%s%lu 0 R",
                                    i == 0 ? "" : " ",
                                    (unsigned long)(3 + i * 3)) < 0) {
            return -1;
        }
    }
    if (vice_helper_file_puts("] >>\nendobj\n", output.file) == EOF) {
        return -1;
    }
    xref_offset = vice_helper_file_tell(output.file);
    if (xref_offset < 0
        || vice_helper_file_printf(output.file, "xref\n0 %u\n"
                                   "0000000000 65535 f \n",
                                   object_count) < 0) {
        return -1;
    }
    for (object = 1; object < object_count; object++) {
        long offset = output.object_offsets[object];

        if (offset < 0
            || vice_helper_file_printf(output.file, "%010ld 00000 n \n",
                                       offset) < 0) {
            return -1;
        }
    }
    return vice_helper_file_printf(
               output.file,
               "trailer\n<< /Size %u /Root 1 0 R >>\n"
               "startxref\n%ld\n%%%%EOF\n",
               object_count, xref_offset) < 0 ? -1 : 0;
}

int ultimate_output_begin(const char *path, int pdf,
                          const PrinterAttr *attributes)
{
    size_t path_length;

    if (output.active || path == NULL || path[0] == '\0'
        || attributes == NULL) {
        return -1;
    }
    path_length = strlen(path) + 1;
    output.path = malloc(path_length);
    if (output.path == NULL) {
        return -1;
    }
    memcpy(output.path, path, path_length);
    output.pdf_mode = pdf != 0;
    output.active = 1;
    return 0;
}

int ultimate_output_page(const char *filename, const uint8_t *png,
                         size_t png_size)
{
    vice_helper_file_t *file;

    if (!output.active || output.failed || png == NULL || png_size == 0) {
        return -1;
    }
    if (output.pdf_mode) {
        if (write_pdf_page(png, png_size) != 0) {
            output.failed = 1;
            DEBUG_LOG("Failed to append a page to Ultimate PDF output.");
            return -1;
        }
        return 0;
    }
    if (filename == NULL) {
        output.failed = 1;
        return -1;
    }
    file = vice_helper_file_open(filename, "wb");
    if (file == NULL) {
        output.failed = 1;
        DEBUG_LOG("Cannot open Ultimate PNG output '%s'.", filename);
        return -1;
    }
    {
        int write_error = write_bytes(file, png, png_size) != 0
            || vice_helper_file_flush(file) != 0;
        int close_error = vice_helper_file_close(file) != 0;

        if (write_error || close_error) {
            output.failed = 1;
            DEBUG_LOG("Failed writing Ultimate PNG output '%s'.", filename);
            return -1;
        }
    }
    return 0;
}

void ultimate_output_mark_failed(void)
{
    output.failed = 1;
}

int ultimate_output_finish(void)
{
    int result = output.failed ? -1 : 0;

    if (output.pdf_mode && write_pdf_trailer() != 0) {
        result = -1;
        DEBUG_LOG("Failed to finalize Ultimate PDF output.");
    }
    if (output.file != NULL
        && vice_helper_file_close(output.file) != 0) {
        result = -1;
        DEBUG_LOG("Failed to close Ultimate PDF output.");
    }
    free(output.path);
    free(output.object_offsets);
    memset(&output, 0, sizeof(output));
    return result;
}

