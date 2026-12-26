/*
 * ultimate-helper.c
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
#define PWG_A4_WIDTH_MM 210
#define PWG_A4_HEIGHT_MM 297
#define PWG_HEADER_SIZE 1796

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
    char *pwg_path;
    int active;
    int pdf_mode;
    int failed;
    vice_helper_file_t *file;
    vice_helper_file_t *pwg_file;
    size_t page_count;
    long *pwg_page_offsets;
    size_t pwg_page_count;
    size_t pwg_page_capacity;
    PrinterAttr attributes;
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

static void pwg_put_u32(uint8_t *header, size_t offset, uint32_t value)
{
    header[offset] = (uint8_t)(value >> 24);
    header[offset + 1] = (uint8_t)(value >> 16);
    header[offset + 2] = (uint8_t)(value >> 8);
    header[offset + 3] = (uint8_t)value;
}

static void pwg_put_float(uint8_t *header, size_t offset, float value)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    pwg_put_u32(header, offset, bits);
}

static void pwg_put_string(uint8_t *header, size_t offset,
                           const char *value)
{
    size_t length = strlen(value);

    if (length > 64) {
        length = 64;
    }
    memcpy(header + offset, value, length);
}

static int write_pwg_page_header(vice_helper_file_t *file,
                                 size_t width, size_t height,
                                 unsigned int dpi_x, unsigned int dpi_y)
{
    uint8_t header[PWG_HEADER_SIZE] = {0};
    uint64_t page_width_points =
        (PWG_A4_WIDTH_MM * 720ULL + 127) / 254;
    uint64_t page_height_points =
        (PWG_A4_HEIGHT_MM * 720ULL + 127) / 254;
    float page_width_float = (float)(PWG_A4_WIDTH_MM * 72.0 / 25.4);
    float page_height_float = (float)(PWG_A4_HEIGHT_MM * 72.0 / 25.4);

    if (width == 0 || height == 0 || width > UINT32_MAX
        || height > UINT32_MAX || width > UINT32_MAX / 3
        || dpi_x == 0 || dpi_y == 0) {
        DEBUG_LOG("%s: Invalid Ultimate PWG page dimensions.", __FUNCTION__);
        return -1;
    }

    pwg_put_string(header, 0, "PwgRaster");
    pwg_put_string(header, 64, "white");
    pwg_put_string(header, 128, "stationery");
    pwg_put_u32(header, 340, 1);
    pwg_put_u32(header, 276, dpi_x);
    pwg_put_u32(header, 280, dpi_y);
    pwg_put_u32(header, 352, (uint32_t)page_width_points);
    pwg_put_u32(header, 356, (uint32_t)page_height_points);
    pwg_put_u32(header, 292, (uint32_t)page_width_points);
    pwg_put_u32(header, 296, (uint32_t)page_height_points);
    pwg_put_float(header, 428, page_width_float);
    pwg_put_float(header, 432, page_height_float);
    pwg_put_float(header, 444, page_width_float);
    pwg_put_float(header, 448, page_height_float);
    pwg_put_string(header, 1732, "iso_a4_210x297mm");
    pwg_put_u32(header, 372, (uint32_t)width);
    pwg_put_u32(header, 376, (uint32_t)height);
    pwg_put_u32(header, 384, 8);
    pwg_put_u32(header, 388, 24);
    pwg_put_u32(header, 392, (uint32_t)(width * 3));
    pwg_put_u32(header, 396, 0);
    pwg_put_u32(header, 400, 19);
    pwg_put_u32(header, 420, 3);
    pwg_put_u32(header, 456, 1);
    pwg_put_u32(header, 460, 1);
    pwg_put_u32(header, 480, 0xffffff);
    pwg_put_u32(header, 472, (uint32_t)width);
    pwg_put_u32(header, 476, (uint32_t)height);

    return vice_helper_file_write(header, 1, sizeof(header), file)
        == sizeof(header) ? 0 : -1;
}

static int ensure_pwg_page_capacity(size_t required)
{
    long *offsets;
    size_t capacity = output.pwg_page_capacity == 0
        ? 4 : output.pwg_page_capacity;

    if (required > UINT32_MAX || required <= output.pwg_page_capacity) {
        return required > UINT32_MAX ? -1 : 0;
    }
    while (capacity < required) {
        if (capacity > SIZE_MAX / 2 / sizeof(*offsets)) {
            return -1;
        }
        capacity *= 2;
    }
    offsets = realloc(output.pwg_page_offsets, capacity * sizeof(*offsets));
    if (offsets == NULL) {
        return -1;
    }
    output.pwg_page_offsets = offsets;
    output.pwg_page_capacity = capacity;
    return 0;
}

static int write_pwg_row(vice_helper_file_t *file, const uint8_t *pixels,
                         size_t width, uint8_t *compressed,
                         size_t compressed_capacity)
{
    size_t input_offset = 0;
    size_t output_offset = 1;

    compressed[0] = 0;
    while (input_offset < width) {
        size_t run = 1;
        const uint8_t *pixel = pixels + input_offset * 3;

        while (run < 128 && input_offset + run < width
               && memcmp(pixel, pixels + (input_offset + run) * 3, 3) == 0) {
            run++;
        }
        if (output_offset > compressed_capacity - 4) {
            return -1;
        }
        compressed[output_offset++] = (uint8_t)(run - 1);
        memcpy(compressed + output_offset, pixel, 3);
        output_offset += 3;
        input_offset += run;
    }
    return vice_helper_file_write(compressed, 1, output_offset, file)
        == output_offset ? 0 : -1;
}

static int write_pwg_page(const uint8_t *bitmap, const uint8_t *palette)
{
    unsigned int dpi_x = output.attributes.dpi_x != 0
        ? output.attributes.dpi_x : 240;
    unsigned int dpi_y = output.attributes.dpi_y != 0
        ? output.attributes.dpi_y : 216;
    uint64_t out_width_64 =
        ((uint64_t)dpi_x * PWG_A4_WIDTH_MM * 10 + 127) / 254;
    uint64_t out_height_64 =
        ((uint64_t)dpi_y * PWG_A4_HEIGHT_MM * 10 + 127) / 254;
    size_t output_width;
    size_t output_height;
    size_t content_width;
    size_t content_height;
    uint64_t scale_numerator = 1;
    uint64_t scale_denominator = 1;
    size_t row_size;
    size_t compressed_capacity;
    uint8_t *row_data = NULL;
    uint8_t *compressed = NULL;
    size_t y;
    int result = -1;

    if (bitmap == NULL || palette == NULL || out_width_64 == 0
        || out_height_64 == 0 || out_width_64 > UINT32_MAX
        || out_height_64 > UINT32_MAX
        || out_width_64 > UINT32_MAX / 3) {
        DEBUG_LOG("%s: Invalid Ultimate PWG page dimensions or source data.", __FUNCTION__);
        return -1;
    }
    output_width = (size_t)out_width_64;
    output_height = (size_t)out_height_64;

    {
        uint64_t source_width =
            ((uint64_t)PNG_PAGE_WIDTH * dpi_x + 120) / 240;
        uint64_t source_height =
            ((uint64_t)PNG_PAGE_HEIGHT * dpi_y + 108) / 216;

        if (source_width == 0 || source_height == 0
            || source_width > UINT32_MAX || source_height > UINT32_MAX) {
            return -1;
        }
        if (source_width > output_width) {
            scale_numerator = output_width;
            scale_denominator = source_width;
        }
        if ((uint64_t)output_height * scale_denominator
            < scale_numerator * source_height) {
            scale_numerator = output_height;
            scale_denominator = source_height;
        }
        content_width =
            (size_t)(source_width * scale_numerator / scale_denominator);
        content_height =
            (size_t)(source_height * scale_numerator / scale_denominator);
    }
    if (content_width == 0 || content_height == 0
        || output_width > (SIZE_MAX - 1) / 4
        || output_width > SIZE_MAX / 3) {
        DEBUG_LOG("%s: Ultimate PWG content cannot fit on A4.", __FUNCTION__);
        return -1;
    }
    row_size = output_width * 3;
    compressed_capacity = 1 + output_width * 4;
    row_data = malloc(row_size);
    compressed = malloc(compressed_capacity);
    if (row_data == NULL || compressed == NULL) {
        DEBUG_LOG("%s: Cannot allocate Ultimate PWG scanline buffers.", __FUNCTION__);
        goto cleanup;
    }
    if (output.pwg_file == NULL) {
        output.pwg_file = vice_helper_file_open(output.pwg_path, "wb");
        if (output.pwg_file == NULL
            || write_bytes(output.pwg_file, "RaS2", 4) != 0) {
            DEBUG_LOG("%s: Cannot open Ultimate PWG output '%s'.", __FUNCTION__,
                      output.pwg_path);
            goto cleanup;
        }
    }
    if (ensure_pwg_page_capacity(output.pwg_page_count + 1) != 0) {
        DEBUG_LOG("%s: Cannot allocate Ultimate PWG page index.", __FUNCTION__);
        goto cleanup;
    }
    output.pwg_page_offsets[output.pwg_page_count] =
        vice_helper_file_tell(output.pwg_file);
    if (output.pwg_page_offsets[output.pwg_page_count] < 0
        || write_pwg_page_header(output.pwg_file, output_width,
                                 output_height, dpi_x, dpi_y) != 0) {
        DEBUG_LOG("%s: Failed to write Ultimate PWG page header.", __FUNCTION__);
        goto cleanup;
    }

    for (y = 0; y < output_height; y++) {
        size_t x;

        memset(row_data, 255, row_size);
        if (y < content_height) {
            size_t source_y =
                (size_t)((uint64_t)y * PNG_PAGE_HEIGHT / content_height);
            const uint8_t *source =
                bitmap + source_y * (PNG_PAGE_WIDTH + 1) + 1;

            for (x = 0; x < content_width; x++) {
                size_t source_x =
                    (size_t)((uint64_t)x * PNG_PAGE_WIDTH / content_width);
                const uint8_t *rgb = palette + (size_t)source[source_x] * 4;
                uint8_t *pixel = row_data + x * 3;

                pixel[0] = rgb[0];
                pixel[1] = rgb[1];
                pixel[2] = rgb[2];
            }
        }
        if (write_pwg_row(output.pwg_file, row_data, output_width,
                          compressed, compressed_capacity) != 0) {
            DEBUG_LOG("%s: Failed to write Ultimate PWG page data.", __FUNCTION__);
            goto cleanup;
        }
    }
    output.pwg_page_count++;
    result = 0;

cleanup:
    free(row_data);
    free(compressed);
    return result;
}

static int finish_pwg_output(void)
{
    size_t page;
    int result = 0;

    if (output.pwg_file == NULL) {
        return 0;
    }
    for (page = 0; page < output.pwg_page_count; page++) {
        long offset = output.pwg_page_offsets[page];

        if (offset > LONG_MAX - 452
            || vice_helper_file_seek(output.pwg_file, offset + 452) != 0) {
            result = -1;
            break;
        }
        {
            uint8_t count[4];
            pwg_put_u32(count, 0, (uint32_t)output.pwg_page_count);
            if (vice_helper_file_write(count, 1, sizeof(count),
                                      output.pwg_file) != sizeof(count)) {
                result = -1;
                break;
            }
        }
    }
    if (vice_helper_file_close(output.pwg_file) != 0) {
        result = -1;
    }
    output.pwg_file = NULL;
    return result;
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
        DEBUG_LOG("%s: Cannot open Ultimate PDF output '%s'.", __FUNCTION__, output.path);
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
        DEBUG_LOG("%s: Invalid PNG page supplied to the Ultimate PDF writer.", __FUNCTION__);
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

int ultimate_output_begin(const char *path, int pdf, const char *pwg_path,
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
    if (pwg_path != NULL) {
        path_length = strlen(pwg_path) + 1;
        output.pwg_path = malloc(path_length);
        if (output.pwg_path == NULL) {
            free(output.path);
            memset(&output, 0, sizeof(output));
            return -1;
        }
        memcpy(output.pwg_path, pwg_path, path_length);
    }
    output.pdf_mode = pdf != 0;
    output.attributes = *attributes;
    output.active = 1;
    return 0;
}

int ultimate_output_page(const char *filename, const uint8_t *png,
                         size_t png_size, const uint8_t *bitmap,
                         const uint8_t *palette)
{
    vice_helper_file_t *file;

    if (!output.active || output.failed || png == NULL || png_size == 0) {
        return -1;
    }
    if (output.pwg_path != NULL
        && write_pwg_page(bitmap, palette) != 0) {
        output.failed = 1;
        return -1;
    }
    if (output.pdf_mode) {
        if (write_pdf_page(png, png_size) != 0) {
            output.failed = 1;
            DEBUG_LOG("%s: Failed to append a page to Ultimate PDF output.", __FUNCTION__);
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
        DEBUG_LOG("%s: Cannot open Ultimate PNG output '%s'.", __FUNCTION__, filename);
        return -1;
    }
    {
        int write_error = write_bytes(file, png, png_size) != 0
            || vice_helper_file_flush(file) != 0;
        int close_error = vice_helper_file_close(file) != 0;

        if (write_error || close_error) {
            output.failed = 1;
            DEBUG_LOG("%s: Failed writing Ultimate PNG output '%s'.", __FUNCTION__, filename);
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

    if (finish_pwg_output() != 0) {
        result = -1;
        DEBUG_LOG("%s: Failed to finalize Ultimate PWG output.", __FUNCTION__);
    }
    if (output.pdf_mode && write_pdf_trailer() != 0) {
        result = -1;
        DEBUG_LOG("%s: Failed to finalize Ultimate PDF output.", __FUNCTION__);
    }
    if (output.file != NULL
        && vice_helper_file_close(output.file) != 0) {
        result = -1;
        DEBUG_LOG("%s: Failed to close Ultimate PDF output.", __FUNCTION__);
    }
    free(output.path);
    free(output.pwg_path);
    free(output.pwg_page_offsets);
    free(output.object_offsets);
    memset(&output, 0, sizeof(output));
    return result;
}

