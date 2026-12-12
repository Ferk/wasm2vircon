/* Appends deterministic DWARF v4 custom sections to a Wasm test module. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Growable byte buffer used to construct section payloads. */
typedef struct Buffer {
  unsigned char *bytes;
  size_t size, capacity;
} Buffer;

/* Ensures enough capacity for one bounded append. */
static int reserve(Buffer *buffer, size_t extra) {
  size_t capacity;
  unsigned char *bytes;
  if (extra > SIZE_MAX - buffer->size)
    return 0;
  if (buffer->size + extra <= buffer->capacity)
    return 1;
  capacity = buffer->capacity == 0 ? 128 : buffer->capacity;
  while (capacity < buffer->size + extra) {
    if (capacity > SIZE_MAX / 2)
      return 0;
    capacity *= 2;
  }
  bytes = realloc(buffer->bytes, capacity);
  if (bytes == NULL)
    return 0;
  buffer->bytes = bytes;
  buffer->capacity = capacity;
  return 1;
}

/* Appends one byte. */
static int append_u8(Buffer *buffer, uint8_t value) {
  if (!reserve(buffer, 1))
    return 0;
  buffer->bytes[buffer->size++] = value;
  return 1;
}

/* Appends a bounded byte sequence. */
static int append_bytes(Buffer *buffer, const void *bytes, size_t size) {
  if (!reserve(buffer, size))
    return 0;
  memcpy(buffer->bytes + buffer->size, bytes, size);
  buffer->size += size;
  return 1;
}

/* Appends an unsigned LEB32 value. */
static int append_uleb(Buffer *buffer, uint32_t value) {
  do {
    uint8_t byte = (uint8_t)(value & 0x7fu);
    value >>= 7;
    if (value != 0)
      byte |= 0x80u;
    if (!append_u8(buffer, byte))
      return 0;
  } while (value != 0);
  return 1;
}

/* Appends one little-endian 16-bit value. */
static int append_u16(Buffer *buffer, uint16_t value) {
  return append_u8(buffer, (uint8_t)value) && append_u8(buffer, (uint8_t)(value >> 8));
}

/* Appends one little-endian 32-bit value. */
static int append_u32(Buffer *buffer, uint32_t value) {
  return append_u8(buffer, (uint8_t)value) && append_u8(buffer, (uint8_t)(value >> 8)) &&
         append_u8(buffer, (uint8_t)(value >> 16)) && append_u8(buffer, (uint8_t)(value >> 24));
}

/* Patches one previously reserved little-endian 32-bit field. */
static void patch_u32(Buffer *buffer, size_t offset, uint32_t value) {
  buffer->bytes[offset] = (uint8_t)value;
  buffer->bytes[offset + 1] = (uint8_t)(value >> 8);
  buffer->bytes[offset + 2] = (uint8_t)(value >> 16);
  buffer->bytes[offset + 3] = (uint8_t)(value >> 24);
}

/* Appends one Wasm custom section with its encoded name. */
static int append_custom_section(Buffer *module, const char *name, const unsigned char *payload, size_t size) {
  Buffer section = {0};
  size_t name_length = strlen(name);
  int success = append_uleb(&section, (uint32_t)name_length) && append_bytes(&section, name, name_length) &&
                append_bytes(&section, payload, size) && append_u8(module, 0) &&
                append_uleb(module, (uint32_t)section.size) && append_bytes(module, section.bytes, section.size);
  free(section.bytes);
  return success;
}

/* Constructs a v4 line program with define_file and an unknown extension. */
static int build_debug_line(Buffer *line, uint16_t version) {
  static const uint8_t standard_lengths[12] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
  static const char filename[] = "fixture.zig";
  size_t unit_length_offset, header_length_offset, header_start;

  unit_length_offset = line->size;
  if (!append_u32(line, 0) || !append_u16(line, version))
    return 0;
  header_length_offset = line->size;
  if (!append_u32(line, 0))
    return 0;
  header_start = line->size;
  if (!append_u8(line, 1) || !append_u8(line, 1) || !append_u8(line, 1) || !append_u8(line, (uint8_t)-5) ||
      !append_u8(line, 14) || !append_u8(line, 13) ||
      !append_bytes(line, standard_lengths, sizeof(standard_lengths)) || !append_u8(line, 0) || !append_u8(line, 0))
    return 0;
  patch_u32(line, header_length_offset, (uint32_t)(line->size - header_start));

  /* DW_LNE_define_file defines file 1 after the initially empty file table. */
  if (!append_u8(line, 0) || !append_uleb(line, 16) || !append_u8(line, 3) ||
      !append_bytes(line, filename, sizeof(filename)) || !append_u8(line, 0) || !append_u8(line, 0) ||
      !append_u8(line, 0) || !append_u8(line, 4) || !append_u8(line, 1) || !append_u8(line, 3) ||
      !append_u8(line, 36))
    return 0;
  /* Unknown extended opcodes must be skipped according to their payload size. */
  if (!append_u8(line, 0) || !append_u8(line, 2) || !append_u8(line, 0x7f) || !append_u8(line, 0x55))
    return 0;
  /* The accepted fixture starts instructions at offset 3 after its local declarations. */
  if (!append_u8(line, 0) || !append_u8(line, 5) || !append_u8(line, 2) || !append_u32(line, 3) ||
      !append_u8(line, 1) ||
      /* The global.set at payload offset 8 starts source line 38. */
      !append_u8(line, 2) || !append_u8(line, 5) ||
      !append_u8(line, 3) || !append_u8(line, 1) || !append_u8(line, 1) ||
      /* The second function starts at code payload offset 18, source line 42. */
      !append_u8(line, 2) || !append_u8(line, 10) ||
      !append_u8(line, 3) || !append_u8(line, 4) || !append_u8(line, 1) ||
      !append_u8(line, 2) || !append_u8(line, 2) ||
      !append_u8(line, 0) || !append_u8(line, 1) || !append_u8(line, 1))
    return 0;
  patch_u32(line, unit_length_offset, (uint32_t)(line->size - unit_length_offset - 4));
  return 1;
}

/* Describe the worker in disjoint-scopes.wat. Its inner block covers the
 * second and fourth calls. Encode the ranges in reverse order and give each
 * a base-address entry so the gap cannot be inferred from table order. */
static int append_disjoint_scopes(Buffer *module, int truncate_ranges) {
  static const unsigned char abbrev[] = {
      1, 0x11, 1, 0x11, 0x01, 0, 0,                         /* CU with low_pc */
      2, 0x2e, 1, 0x11, 0x01, 0x12, 0x06, 0, 0,             /* subprogram with low/high_pc */
      3, 0x05, 0, 0x03, 0x08, 0x49, 0x13, 0x02, 0x18, 0, 0, /* parameter */
      4, 0x0b, 1, 0x55, 0x17, 0, 0,                         /* lexical block with ranges */
      5, 0x34, 0, 0x03, 0x08, 0x49, 0x13, 0x02, 0x18, 0, 0, /* variable */
      6, 0x24, 0, 0x0b, 0x0b, 0x3e, 0x0b, 0, 0,             /* base type */
      0,
  };
  static const unsigned char local0[] = {4, 0xed, 0, 0, 0x9f};
  static const unsigned char local1[] = {4, 0xed, 0, 1, 0x9f};
  Buffer info = {0}, ranges = {0};
  size_t outer_type = 0, inner_type = 0;
  const uint32_t worker_start = 11, worker_end = 48;
  int success = append_u32(&info, 0) && append_u16(&info, 4) &&
                append_u32(&info, 0) && append_u8(&info, 4) &&
                append_u8(&info, 1) && append_u32(&info, worker_start) &&
                append_u8(&info, 2) && append_u32(&info, worker_start) &&
                append_u32(&info, worker_end - worker_start) &&
                append_u8(&info, 3) && append_bytes(&info, "value", sizeof("value"));
  outer_type = info.size;
  success = success && append_u32(&info, 0) && append_bytes(&info, local0, sizeof(local0)) &&
            append_u8(&info, 4) && append_u32(&info, 0) &&
            append_u8(&info, 5) && append_bytes(&info, "value", sizeof("value"));
  inner_type = info.size;
  success = success && append_u32(&info, 0) && append_bytes(&info, local1, sizeof(local1)) &&
            append_u8(&info, 0) && append_u8(&info, 0);
  if (success) {
    patch_u32(&info, outer_type, (uint32_t)info.size);
    patch_u32(&info, inner_type, (uint32_t)info.size);
    success = append_u8(&info, 6) && append_u8(&info, 4) && append_u8(&info, 5) && append_u8(&info, 0);
  }
  if (success) {
    patch_u32(&info, 0, (uint32_t)(info.size - 4));
    success = append_u32(&ranges, UINT32_MAX) && append_u32(&ranges, 33) &&
              append_u32(&ranges, 0) && append_u32(&ranges, 7) &&
              append_u32(&ranges, UINT32_MAX) && append_u32(&ranges, worker_start) &&
              append_u32(&ranges, 8) && append_u32(&ranges, 15) &&
              (truncate_ranges || (append_u32(&ranges, 0) && append_u32(&ranges, 0))) &&
              append_custom_section(module, ".debug_info", info.bytes, info.size) &&
              append_custom_section(module, ".debug_abbrev", abbrev, sizeof(abbrev)) &&
              append_custom_section(module, ".debug_ranges", ranges.bytes, ranges.size);
  }
  free(ranges.bytes);
  free(info.bytes);
  return success;
}

/* Reads the complete base module into owned memory. */
static int read_file(const char *path, Buffer *buffer) {
  FILE *file = fopen(path, "rb");
  long length;
  if (file == NULL || fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
      fseek(file, 0, SEEK_SET) != 0 || !reserve(buffer, (size_t)length)) {
    if (file != NULL)
      fclose(file);
    return 0;
  }
  buffer->size = (size_t)length;
  if (fread(buffer->bytes, 1, buffer->size, file) != buffer->size) {
    fclose(file);
    return 0;
  }
  return fclose(file) == 0;
}

/* Writes the augmented module used by CLI regression tests. */
int main(int argc, char **argv) {
  static const unsigned char debug_info[] = {4, 0, 0, 0};
  static const unsigned char relocation[] = {0, 0};
  Buffer module = {0}, line = {0};
  FILE *output;
  int status = 1;

  if (argc != 3 && argc != 4)
    goto done;
  const char *mode = argc == 4 ? argv[3] : "";
  int unsupported = strcmp(mode, "unsupported-version") == 0;
  int truncated = strcmp(mode, "truncated-ranges") == 0;
  int disjoint = truncated || strcmp(mode, "disjoint-scopes") == 0;
  if ((argc == 4 && !unsupported && !disjoint) ||
      !read_file(argv[1], &module) || !build_debug_line(&line, unsupported ? 6 : 4) ||
      !(disjoint ? append_disjoint_scopes(&module, truncated)
                 : append_custom_section(&module, ".debug_info", debug_info, sizeof(debug_info))) ||
      !append_custom_section(&module, ".debug_line", line.bytes, line.size) ||
      !append_custom_section(&module, "reloc..debug_line", relocation, sizeof(relocation)))
    goto done;
  output = fopen(argv[2], "wb");
  if (output == NULL)
    goto done;
  if (fwrite(module.bytes, 1, module.size, output) == module.size)
    status = 0;
  if (fclose(output) != 0)
    status = 1;
done:
  free(module.bytes);
  free(line.bytes);
  return status;
}
