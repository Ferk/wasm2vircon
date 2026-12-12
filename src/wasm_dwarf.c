/* WebAssembly DWARF line extraction and debug-custom-section filtering. */

#include "wasm_dwarf.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* One bounded byte reader used only for sections and DWARF line programs. */
typedef struct Reader {
  const unsigned char *bytes;
  size_t size;
  size_t offset;
} Reader;

/* One decoded DWARF file-table entry. */
typedef struct DwarfFile {
  char *path;
} DwarfFile;

/* Copies a nullable string into owned storage. */
static char *copy_string(const char *source) {
  size_t size;
  char *copy;
  if (source == NULL)
    return NULL;
  size = strlen(source) + 1;
  copy = malloc(size);
  if (copy != NULL)
    memcpy(copy, source, size);
  return copy;
}

/* Reads one byte while enforcing the current section boundary. */
static bool read_u8(Reader *reader, uint8_t *value) {
  if (reader->offset >= reader->size)
    return false;
  *value = reader->bytes[reader->offset++];
  return true;
}

/* Reads a little-endian 16-bit value. */
static bool read_u16(Reader *reader, uint16_t *value) {
  if (reader->size - reader->offset < 2)
    return false;
  *value = (uint16_t)(reader->bytes[reader->offset] | ((uint16_t)reader->bytes[reader->offset + 1] << 8));
  reader->offset += 2;
  return true;
}

/* Reads a little-endian 32-bit value. */
static bool read_u32(Reader *reader, uint32_t *value) {
  if (reader->size - reader->offset < 4)
    return false;
  *value = (uint32_t)reader->bytes[reader->offset] | ((uint32_t)reader->bytes[reader->offset + 1] << 8) |
           ((uint32_t)reader->bytes[reader->offset + 2] << 16) |
           ((uint32_t)reader->bytes[reader->offset + 3] << 24);
  reader->offset += 4;
  return true;
}

/* Reads one bounded unsigned LEB128 value up to 32 bits. */
static bool read_uleb32(Reader *reader, uint32_t *value) {
  uint32_t result = 0;
  unsigned shift = 0;
  uint8_t byte;
  while (shift < 35 && read_u8(reader, &byte)) {
    if (shift == 28 && (byte & 0x70u) != 0)
      return false;
    result |= (uint32_t)(byte & 0x7fu) << shift;
    if ((byte & 0x80u) == 0) {
      *value = result;
      return true;
    }
    shift += 7;
  }
  return false;
}

/* Reads one bounded signed LEB128 value up to 32 bits. */
static bool read_sleb32(Reader *reader, int32_t *value) {
  uint32_t result = 0;
  unsigned shift = 0;
  uint8_t byte;
  do {
    if (shift >= 35 || !read_u8(reader, &byte))
      return false;
    result |= (uint32_t)(byte & 0x7fu) << shift;
    shift += 7;
  } while ((byte & 0x80u) != 0);
  if (shift < 32 && (byte & 0x40u) != 0)
    result |= UINT32_MAX << shift;
  *value = (int32_t)result;
  return true;
}

/* Reads a Wasm/DWARF byte string without assuming UTF-8 validity. */
static bool read_string(Reader *reader, char **text) {
  size_t start = reader->offset;
  size_t length;
  while (reader->offset < reader->size && reader->bytes[reader->offset] != 0)
    ++reader->offset;
  if (reader->offset >= reader->size)
    return false;
  length = reader->offset - start;
  *text = malloc(length + 1);
  if (*text == NULL)
    return false;
  memcpy(*text, reader->bytes + start, length);
  (*text)[length] = '\0';
  ++reader->offset;
  return true;
}

/* Returns whether a custom section is DWARF data or its relocation metadata. */
static bool is_dwarf_section_name(const char *name) {
  const char *candidate = name;
  if (strncmp(candidate, "reloc.", 6) == 0)
    candidate += 6;
  return strncmp(candidate, ".debug_", 7) == 0 || strncmp(candidate, ".zdebug_", 8) == 0;
}

/* Appends a discovered DWARF custom-section name to reportable metadata. */
static bool append_section_name(WasmDwarfInfo *info, const char *name, Diagnostics *diagnostics) {
  char **names;
  char *copy;
  if (info->section_count == SIZE_MAX / sizeof(*names))
    return false;
  copy = copy_string(name);
  names = realloc(info->section_names, (info->section_count + 1) * sizeof(*names));
  if (copy == NULL || names == NULL) {
    free(copy);
    diagnostics_error(diagnostics, "out of memory recording Wasm DWARF sections");
    return false;
  }
  info->section_names = names;
  info->section_names[info->section_count++] = copy;
  info->present = true;
  return true;
}

/* Joins one DWARF directory and filename without normalizing source identity. */
static char *join_path(const char *directory, const char *name) {
  size_t directory_length = directory == NULL ? 0 : strlen(directory);
  size_t name_length = strlen(name);
  bool separator = directory_length != 0 && directory[directory_length - 1] != '/' &&
                   directory[directory_length - 1] != '\\';
  char *path = malloc(directory_length + (separator ? 1 : 0) + name_length + 1);
  if (path == NULL)
    return NULL;
  if (directory_length != 0)
    memcpy(path, directory, directory_length);
  if (separator)
    path[directory_length++] = '/';
  memcpy(path + directory_length, name, name_length + 1);
  return path;
}

/* Releases one temporary DWARF directory/file table. */
static void dispose_strings(char **items, size_t count) {
  size_t index;
  for (index = 0; index < count; ++index)
    free(items[index]);
  free(items);
}

/* Appends one string to a growable temporary table. */
static bool append_string(char ***items, size_t *count, char *text) {
  char **grown;
  if (*count == SIZE_MAX / sizeof(*grown))
    return false;
  grown = realloc(*items, (*count + 1) * sizeof(*grown));
  if (grown == NULL)
    return false;
  *items = grown;
  (*items)[(*count)++] = text;
  return true;
}

/* Reads and appends a DWARF v2-v4 file entry. */
static bool read_file_entry(Reader *reader, char **directories, size_t directory_count, DwarfFile **files,
                            size_t *file_count) {
  char *name = NULL;
  char *path = NULL;
  DwarfFile *grown;
  uint32_t directory_index, ignored;
  if (!read_string(reader, &name) || !read_uleb32(reader, &directory_index) || !read_uleb32(reader, &ignored) ||
      !read_uleb32(reader, &ignored))
    goto fail;
  if (directory_index > directory_count)
    goto fail;
  path = join_path(directory_index == 0 ? NULL : directories[directory_index - 1], name);
  if (path == NULL)
    goto fail;
  grown = realloc(*files, (*file_count + 1) * sizeof(*grown));
  if (grown == NULL)
    goto fail;
  *files = grown;
  (*files)[*file_count].path = path;
  ++*file_count;
  free(name);
  return true;
fail:
  free(name);
  free(path);
  return false;
}

/* Appends one line row using a stable copy of its current file path. */
static bool append_row(WasmDwarfLineRow **rows, size_t *count, uint32_t address, uint32_t line, uint32_t column,
                       uint32_t file, const DwarfFile *files, size_t file_count, bool end_sequence, bool is_statement, size_t sequence) {
  WasmDwarfLineRow *grown;
  char *path;
  if (file == 0 || file > file_count)
    return true;
  if (*count == SIZE_MAX / sizeof(**rows))
    return false;
  path = copy_string(files[file - 1].path);
  if (path == NULL)
    return false;
  grown = realloc(*rows, (*count + 1) * sizeof(*grown));
  if (grown == NULL) {
    free(path);
    return false;
  }
  *rows = grown;
  (*rows)[*count].address = address;
  (*rows)[*count].line = line;
  (*rows)[*count].column = column;
  (*rows)[*count].file = path;
  (*rows)[*count].end_sequence = end_sequence;
  (*rows)[*count].is_statement = is_statement;
  (*rows)[*count].sequence = sequence;
  (*rows)[*count].statement = NULL;
  ++*count;
  return true;
}

/* Releases decoded rows and their source filenames. */
static void dispose_rows(WasmDwarfLineRow *rows, size_t count) {
  size_t index;
  for (index = 0; index < count; ++index)
    free(rows[index].file);
  free(rows);
}

/* Records a nonfatal reason why source lines could not be decoded. */
static bool set_line_error(WasmDwarfInfo *info, const char *message, Diagnostics *diagnostics) {
  free(info->line_error);
  info->line_error = copy_string(message);
  if (info->line_error == NULL) {
    diagnostics_error(diagnostics, "out of memory recording DWARF line-table status");
    return false;
  }
  info->line_table_supported = false;
  return true;
}

/* Decodes one DWARF v2-v4 line unit, including define_file and unknown extensions. */
static bool parse_line_unit(Reader *section, WasmDwarfLineRow **rows, size_t *row_count, WasmDwarfInfo *info,
                            Diagnostics *diagnostics) {
  Reader unit, header;
  uint32_t unit_length, header_length;
  uint16_t version;
  uint8_t minimum_instruction_length, maximum_operations = 1, default_is_stmt;
  uint8_t line_range, opcode_base, byte;
  int8_t line_base;
  uint8_t *standard_lengths = NULL;
  char **directories = NULL;
  size_t directory_count = 0;
  DwarfFile *files = NULL;
  size_t file_count = 0, index;
  uint32_t address = 0, file = 1, line = 1, column = 0;
  bool address_valid = true, is_statement;
  size_t sequence = *row_count;
  bool success = false;

  if (!read_u32(section, &unit_length) || unit_length == UINT32_MAX || unit_length > section->size - section->offset)
    return set_line_error(info, "unsupported or malformed DWARF64 line unit", diagnostics);
  unit.bytes = section->bytes + section->offset;
  unit.size = unit_length;
  unit.offset = 0;
  section->offset += unit_length;
  if (!read_u16(&unit, &version))
    return set_line_error(info, "truncated DWARF line-unit header", diagnostics);
  info->line_version = version;
  if (version < 2 || version > 4)
    return set_line_error(info, "only DWARF v2-v4 line tables are currently supported", diagnostics);
  if (!read_u32(&unit, &header_length) || header_length > unit.size - unit.offset)
    return set_line_error(info, "malformed DWARF line-table prologue", diagnostics);
  header.bytes = unit.bytes + unit.offset;
  header.size = header_length;
  header.offset = 0;
  unit.offset += header_length;
  if (!read_u8(&header, &minimum_instruction_length) ||
      (version >= 4 && !read_u8(&header, &maximum_operations)) || !read_u8(&header, &default_is_stmt) ||
      !read_u8(&header, &byte))
    goto malformed;
  is_statement = default_is_stmt != 0;
  line_base = (int8_t)byte;
  if (!read_u8(&header, &line_range) || !read_u8(&header, &opcode_base) || line_range == 0 || opcode_base == 0 ||
      maximum_operations != 1)
    goto malformed;
  standard_lengths = calloc(opcode_base, 1);
  if (standard_lengths == NULL)
    goto memory_failure;
  for (index = 1; index < opcode_base; ++index)
    if (!read_u8(&header, &standard_lengths[index]))
      goto malformed;
  for (;;) {
    char *directory = NULL;
    if (!read_string(&header, &directory))
      goto malformed;
    if (directory[0] == '\0') {
      free(directory);
      break;
    }
    if (!append_string(&directories, &directory_count, directory)) {
      free(directory);
      goto memory_failure;
    }
  }
  for (;;) {
    if (header.offset >= header.size)
      goto malformed;
    if (header.bytes[header.offset] == 0) {
      ++header.offset;
      break;
    }
    if (!read_file_entry(&header, directories, directory_count, &files, &file_count))
      goto malformed;
  }
  if (header.offset != header.size)
    goto malformed;

  while (unit.offset < unit.size) {
    uint8_t opcode;
    if (!read_u8(&unit, &opcode))
      goto malformed;
    if (opcode == 0) {
      uint32_t length;
      size_t end;
      uint8_t extended;
      if (!read_uleb32(&unit, &length) || length == 0 || length > unit.size - unit.offset)
        goto malformed;
      end = unit.offset + length;
      if (!read_u8(&unit, &extended))
        goto malformed;
      if (extended == 1) {
        if (address_valid &&
            !append_row(rows, row_count, address, line, column, file, files, file_count, true, is_statement, sequence))
          goto memory_failure;
        sequence = *row_count;
        address = 0;
        address_valid = true;
        file = 1;
        line = 1;
        column = 0;
        is_statement = default_is_stmt != 0;
      } else if (extended == 2) {
        uint32_t value = 0;
        size_t shift = 0;
        while (unit.offset < end && shift < 32)
          value |= (uint32_t)unit.bytes[unit.offset++] << (shift++ * 8);
        address = value;
        /* Some linked Wasm producers retain 0xffffffff placeholder sequences.
         * Advancing those would wrap into plausible but misleading addresses. */
        address_valid = value != UINT32_MAX;
      } else if (extended == 3) {
        Reader entry = {unit.bytes + unit.offset, end - unit.offset, 0};
        if (!read_file_entry(&entry, directories, directory_count, &files, &file_count) || entry.offset != entry.size)
          goto malformed;
      }
      /* Unknown/newer extended opcodes are bounded and safely skipped. */
      unit.offset = end;
      continue;
    }
    if (opcode >= opcode_base) {
      uint8_t adjusted = (uint8_t)(opcode - opcode_base);
      uint32_t advance = (uint32_t)(adjusted / line_range) * minimum_instruction_length;
      int64_t next_line = (int64_t)line + line_base + adjusted % line_range;
      if (address_valid && advance > UINT32_MAX - address)
        address_valid = false;
      else if (address_valid)
        address += advance;
      if (next_line < 0 || next_line > UINT32_MAX)
        goto malformed;
      line = (uint32_t)next_line;
      if (address_valid &&
          !append_row(rows, row_count, address, line, column, file, files, file_count, false, is_statement, sequence))
        goto memory_failure;
      continue;
    }
    if (opcode == 1) {
      if (address_valid &&
          !append_row(rows, row_count, address, line, column, file, files, file_count, false, is_statement, sequence))
        goto memory_failure;
    } else if (opcode == 2) {
      uint32_t advance;
      if (!read_uleb32(&unit, &advance))
        goto malformed;
      if (minimum_instruction_length != 0 && advance > UINT32_MAX / minimum_instruction_length)
        address_valid = false;
      else {
        advance *= minimum_instruction_length;
        if (address_valid && advance > UINT32_MAX - address)
          address_valid = false;
        else if (address_valid)
          address += advance;
      }
    } else if (opcode == 3) {
      int32_t advance;
      int64_t next_line;
      if (!read_sleb32(&unit, &advance))
        goto malformed;
      next_line = (int64_t)line + advance;
      if (next_line < 0 || next_line > UINT32_MAX)
        goto malformed;
      line = (uint32_t)next_line;
    } else if (opcode == 4) {
      if (!read_uleb32(&unit, &file))
        goto malformed;
    } else if (opcode == 5) {
      if (!read_uleb32(&unit, &column))
        goto malformed;
    } else if (opcode == 6) {
      is_statement = !is_statement;
    } else if (opcode == 8) {
      uint32_t advance = (uint32_t)((255u - opcode_base) / line_range) * minimum_instruction_length;
      if (address_valid && advance > UINT32_MAX - address)
        address_valid = false;
      else if (address_valid)
        address += advance;
    } else if (opcode == 9) {
      uint16_t advance;
      if (!read_u16(&unit, &advance))
        goto malformed;
      if (address_valid && advance > UINT32_MAX - address)
        address_valid = false;
      else if (address_valid)
        address += advance;
    } else {
      uint8_t operand_count = standard_lengths[opcode];
      while (operand_count-- != 0) {
        uint32_t ignored;
        if (!read_uleb32(&unit, &ignored))
          goto malformed;
      }
    }
  }
  success = true;
  goto done;

malformed:
  success = set_line_error(info, "malformed or unsupported DWARF v2-v4 line program", diagnostics);
  goto done;
memory_failure:
  diagnostics_error(diagnostics, "out of memory decoding DWARF line information");
done:
  free(standard_lengths);
  dispose_strings(directories, directory_count);
  for (index = 0; index < file_count; ++index)
    free(files[index].path);
  free(files);
  return success;
}

/* Parses every line unit while keeping unsupported DWARF nonfatal to translation. */
static bool parse_line_section(const unsigned char *bytes, size_t size, WasmDwarfLineRow **rows, size_t *row_count,
                               WasmDwarfInfo *info, Diagnostics *diagnostics) {
  Reader section = {bytes, size, 0};
  if (info->line_table_present && !info->line_table_supported)
    return true;
  info->line_table_present = true;
  info->line_table_supported = true;
  while (section.offset < section.size) {
    if (!parse_line_unit(&section, rows, row_count, info, diagnostics))
      return false;
    if (!info->line_table_supported)
      break;
  }
  return true;
}

/* Reads defined-function spans from the Wasm code section. */
bool wasm_read_code_spans(const unsigned char *bytes, size_t size, size_t *code_offset,
                          WasmCodeSpan **spans, size_t *span_count, Diagnostics *diagnostics) {
  Reader module = {bytes, size, 8};
  while (module.offset < module.size) {
    uint8_t id;
    uint32_t section_size;
    size_t end;
    if (!read_u8(&module, &id) || !read_uleb32(&module, &section_size) || section_size > module.size - module.offset) {
      diagnostics_error(diagnostics, "malformed Wasm section while locating DWARF function ranges");
      return false;
    }
    end = module.offset + section_size;
    if (id == 10) {
      *code_offset = module.offset;
      Reader code = {module.bytes + module.offset, section_size, 0};
      uint32_t count, index;
      if (!read_uleb32(&code, &count))
        goto malformed_code;
      *spans = calloc(count, sizeof(**spans));
      if (count != 0 && *spans == NULL) {
        diagnostics_error(diagnostics, "out of memory recording Wasm function ranges");
        return false;
      }
      *span_count = count;
      for (index = 0; index < count; ++index) {
        uint32_t body_size;
        if (!read_uleb32(&code, &body_size) || body_size > code.size - code.offset)
          goto malformed_code;
        /* WebAssembly DWARF addresses are offsets within the code-section
         * payload, including its function-count prefix. */
        (*spans)[index].start = (uint32_t)code.offset;
        (*spans)[index].end = (*spans)[index].start + body_size;
        code.offset += body_size;
      }
      return true;
    }
    module.offset = end;
  }
  return true;

malformed_code:
  free(*spans);
  *spans = NULL;
  *span_count = 0;
  diagnostics_error(diagnostics, "malformed Wasm code section while locating DWARF function ranges");
  return false;
}

/* Chooses the earliest usable line row in each original function body. */
static bool associate_function_rows(WasmDwarfInfo *info, const WasmCodeSpan *spans, size_t span_count,
                                    const WasmDwarfLineRow *rows, size_t row_count, Diagnostics *diagnostics) {
  size_t function_index;
  info->functions = calloc(span_count, sizeof(*info->functions));
  if (span_count != 0 && info->functions == NULL) {
    diagnostics_error(diagnostics, "out of memory associating DWARF functions");
    return false;
  }
  info->function_count = span_count;
  for (function_index = 0; function_index < span_count; ++function_index) {
    const WasmDwarfLineRow *best = NULL;
    size_t row_index;
    info->functions[function_index].defined_function_index = function_index;
    info->functions[function_index].body = spans[function_index];
    for (row_index = 0; row_index < row_count; ++row_index) {
      const WasmDwarfLineRow *row = &rows[row_index];
      if (!row->end_sequence && row->line != 0 && row->address >= spans[function_index].start &&
          row->address < spans[function_index].end && (best == NULL || row->address < best->address))
        best = row;
    }
    if (best != NULL) {
      info->functions[function_index].file = copy_string(best->file);
      if (info->functions[function_index].file == NULL) {
        diagnostics_error(diagnostics, "out of memory associating DWARF source paths");
        return false;
      }
      info->functions[function_index].line = best->line;
      info->functions[function_index].column = best->column;
    }
  }
  return true;
}

/* Builds a Binaryen-safe module view and independently extracts line metadata. */
bool wasm_dwarf_prepare_input(const char *contents, size_t size, char **filtered, size_t *filtered_size,
                              WasmDwarfInfo *info, Diagnostics *diagnostics) {
  const unsigned char *bytes = (const unsigned char *)contents;
  Reader module = {bytes, size, 8};
  unsigned char *output;
  size_t output_size = 8;
  WasmDwarfLineRow *rows = NULL;
  size_t row_count = 0;
  WasmCodeSpan *spans = NULL;
  size_t span_count = 0;
  bool success = false;

  memset(info, 0, sizeof(*info));
  *filtered = NULL;
  *filtered_size = 0;
  if (size < 8 || memcmp(bytes, "\0asm\1\0\0\0", 8) != 0) {
    diagnostics_error(diagnostics, "input has no valid Wasm header while scanning custom sections");
    return false;
  }
  output = malloc(size == 0 ? 1 : size);
  if (output == NULL) {
    diagnostics_error(diagnostics, "out of memory filtering Wasm debug sections");
    return false;
  }
  memcpy(output, bytes, 8);
  while (module.offset < module.size) {
    size_t section_start = module.offset;
    uint8_t id;
    uint32_t section_size;
    size_t section_end;
    bool omit = false;
    if (!read_u8(&module, &id) || !read_uleb32(&module, &section_size) || section_size > module.size - module.offset) {
      diagnostics_error(diagnostics, "malformed Wasm section while scanning custom sections");
      goto done;
    }
    section_end = module.offset + section_size;
    if (id == 0) {
      Reader custom = {module.bytes + module.offset, section_size, 0};
      uint32_t name_length;
      if (read_uleb32(&custom, &name_length) && name_length <= custom.size - custom.offset) {
        char *name = malloc((size_t)name_length + 1);
        if (name == NULL) {
          diagnostics_error(diagnostics, "out of memory scanning Wasm custom-section name");
          goto done;
        }
        memcpy(name, custom.bytes + custom.offset, name_length);
        name[name_length] = '\0';
        custom.offset += name_length;
        WasmDwarfSection payload = {custom.bytes + custom.offset, custom.size - custom.offset};
        if (strcmp(name, ".debug_info") == 0)
          info->debug_info = payload;
        else if (strcmp(name, ".debug_abbrev") == 0)
          info->debug_abbrev = payload;
        else if (strcmp(name, ".debug_str") == 0)
          info->debug_str = payload;
        else if (strcmp(name, ".debug_loc") == 0)
          info->debug_loc = payload;
        else if (strcmp(name, ".debug_ranges") == 0)
          info->debug_ranges = payload;
        omit = is_dwarf_section_name(name);
        if (omit && !append_section_name(info, name, diagnostics)) {
          free(name);
          goto done;
        }
        if (strcmp(name, ".debug_line") == 0 &&
            !parse_line_section(custom.bytes + custom.offset, custom.size - custom.offset, &rows, &row_count, info,
                                diagnostics)) {
          free(name);
          goto done;
        }
        if (strcmp(name, ".zdebug_line") == 0) {
          info->line_table_present = true;
          if (!set_line_error(info, "compressed .zdebug_line data is accepted but not decoded", diagnostics)) {
            free(name);
            goto done;
          }
        }
        free(name);
      }
    }
    if (!omit) {
      size_t section_bytes = section_end - section_start;
      memcpy(output + output_size, bytes + section_start, section_bytes);
      output_size += section_bytes;
    }
    module.offset = section_end;
  }
  if (info->line_table_supported) {
    if (!wasm_read_code_spans(bytes, size, &info->code_offset, &spans, &span_count, diagnostics) ||
        !associate_function_rows(info, spans, span_count, rows, row_count, diagnostics))
      goto done;
  }
  if (info->line_table_supported) {
    info->rows = rows;
    info->row_count = row_count;
    rows = NULL;
    row_count = 0;
  }
  *filtered = (char *)output;
  *filtered_size = output_size;
  output = NULL;
  success = true;
done:
  free(output);
  free(spans);
  dispose_rows(rows, row_count);
  if (!success)
    wasm_dwarf_dispose(info);
  return success;
}

/* Records a Binaryen-retained internal name for one original defined function. */
bool wasm_dwarf_set_function_name(WasmDwarfInfo *info, size_t defined_index, const char *name,
                                  Diagnostics *diagnostics) {
  char *copy;
  if (defined_index >= info->function_count)
    return true;
  copy = copy_string(name);
  if (copy == NULL) {
    diagnostics_error(diagnostics, "out of memory recording DWARF function identity");
    return false;
  }
  free(info->functions[defined_index].function_name);
  info->functions[defined_index].function_name = copy;
  return true;
}

/* Finds the best source record after normalization may have removed functions. */
const WasmDwarfFunctionLocation *wasm_dwarf_find_function(const WasmDwarfInfo *info, const char *name,
                                                          size_t defined_index) {
  size_t index;
  if (name != NULL)
    for (index = 0; index < info->function_count; ++index)
      if (info->functions[index].function_name != NULL && strcmp(info->functions[index].function_name, name) == 0)
        return &info->functions[index];
  if (defined_index < info->function_count &&
      (name == NULL || info->functions[defined_index].function_name == NULL))
    return &info->functions[defined_index];
  return NULL;
}

/* Releases all retained DWARF metadata. */
void wasm_dwarf_dispose(WasmDwarfInfo *info) {
  size_t index;
  for (index = 0; index < info->section_count; ++index)
    free(info->section_names[index]);
  for (index = 0; index < info->function_count; ++index) {
    free(info->functions[index].function_name);
    free(info->functions[index].file);
  }
  free(info->section_names);
  free(info->functions);
  free(info->line_error);
  dispose_rows(info->rows, info->row_count);
  memset(info, 0, sizeof(*info));
}

/* The variable reader handles the DWARF32 v4 forms used by linked Wasm.
 * Other forms abandon that CU without affecting translation or line data. */
enum {
  DW_TAG_parameter = 0x05, DW_TAG_lexical_block = 0x0b, DW_TAG_unit = 0x11,
  DW_TAG_base_type = 0x24, DW_TAG_function = 0x2e, DW_TAG_variable = 0x34,
  DW_AT_location = 0x02, DW_AT_name = 0x03, DW_AT_size = 0x0b, DW_AT_low_pc = 0x11,
  DW_AT_high_pc = 0x12, DW_AT_start_scope = 0x2c, DW_AT_encoding = 0x3e, DW_AT_frame_base = 0x40, DW_AT_type = 0x49,
  DW_AT_ranges = 0x55,
  DW_FORM_addr = 0x01, DW_FORM_data2 = 0x05, DW_FORM_data4 = 0x06, DW_FORM_data8 = 0x07,
  DW_FORM_string = 0x08, DW_FORM_data1 = 0x0b, DW_FORM_flag = 0x0c, DW_FORM_sdata = 0x0d,
  DW_FORM_strp = 0x0e, DW_FORM_udata = 0x0f, DW_FORM_ref4 = 0x13, DW_FORM_sec_offset = 0x17,
  DW_FORM_exprloc = 0x18, DW_FORM_flag_present = 0x19,
  DW_OP_fbreg = 0x91, DW_OP_WASM_location = 0xed, DW_OP_stack_value = 0x9f,
  DW_ATE_float = 4, DW_ATE_signed = 5, DW_ATE_unsigned = 7
};

typedef struct DwarfValue {
  uint32_t number;
  WasmDwarfSection bytes;
} DwarfValue;

typedef struct DwarfVariableDie {
  uint32_t tag, low, high, type, encoding, size;
  bool children, has_low, has_high, absolute_high, has_type;
  const char *name;
  WasmDwarfSection location, frame_base;
  uint32_t loc_offset;
  bool has_loc_offset, has_start_scope;
  uint32_t ranges_offset;
  bool has_ranges_offset;
} DwarfVariableDie;

static const char *dwarf_section_string(WasmDwarfSection section, size_t offset) {
  if (offset >= section.size || memchr(section.bytes + offset, 0, section.size - offset) == NULL)
    return NULL;
  return (const char *)section.bytes + offset;
}

static bool read_die_value(Reader *data, uint32_t form, DwarfValue *value) {
  uint8_t byte;
  uint16_t half;
  int32_t signed_value;
  switch (form) {
  case DW_FORM_data1: case DW_FORM_flag:
    if (!read_u8(data, &byte))
      return false;
    value->number = byte;
    return true;
  case DW_FORM_data2:
    if (!read_u16(data, &half))
      return false;
    value->number = half;
    return true;
  case DW_FORM_addr: case DW_FORM_data4: case DW_FORM_strp: case DW_FORM_ref4: case DW_FORM_sec_offset:
    return read_u32(data, &value->number);
  case DW_FORM_udata:
    return read_uleb32(data, &value->number);
  case DW_FORM_sdata:
    if (!read_sleb32(data, &signed_value))
      return false;
    value->number = (uint32_t)signed_value;
    return true;
  case DW_FORM_flag_present:
    value->number = 1;
    return true;
  case DW_FORM_data8:
    if (data->size - data->offset < 8)
      return false;
    data->offset += 8;
    return true;
  case DW_FORM_string: {
    const char *name = dwarf_section_string((WasmDwarfSection){data->bytes, data->size}, data->offset);
    if (name == NULL)
      return false;
    size_t size = strlen(name) + 1;
    value->bytes = (WasmDwarfSection){data->bytes + data->offset, size};
    data->offset += size;
    return true;
  }
  case DW_FORM_exprloc:
    if (!read_uleb32(data, &value->number) || value->number > data->size - data->offset)
      return false;
    value->bytes = (WasmDwarfSection){data->bytes + data->offset, value->number};
    data->offset += value->number;
    return true;
  default:
    return false;
  }
}

static bool read_variable_die(Reader *data, Reader abbrev, WasmDwarfSection strings, DwarfVariableDie *die) {
  uint32_t wanted, code, tag;
  uint8_t children;
  if (!read_uleb32(data, &wanted))
    return false;
  if (wanted == 0)
    return true;
  while (read_uleb32(&abbrev, &code) && code != 0 &&
         read_uleb32(&abbrev, &tag) && read_u8(&abbrev, &children)) {
    uint32_t attr, form;
    while (read_uleb32(&abbrev, &attr) && read_uleb32(&abbrev, &form)) {
      if (attr == 0 || form == 0) {
        if (attr != 0 || form != 0)
          return false;
        if (code != wanted)
          break;
        die->tag = tag;
        die->children = children != 0;
        return true;
      }
      if (code != wanted)
        continue;
      DwarfValue v = {0};
      if (!read_die_value(data, form, &v))
        return false;
      switch (attr) {
      case DW_AT_name:
        if (form == DW_FORM_strp)
          die->name = dwarf_section_string(strings, v.number);
        else if (form == DW_FORM_string)
          die->name = (const char *)v.bytes.bytes;
        break;
      case DW_AT_low_pc:
        die->has_low = form == DW_FORM_addr;
        die->low = v.number;
        break;
      case DW_AT_high_pc:
        die->has_high = form == DW_FORM_addr || form == DW_FORM_data4 || form == DW_FORM_udata;
        die->absolute_high = form == DW_FORM_addr;
        die->high = v.number;
        break;
      case DW_AT_type:
        die->has_type = form == DW_FORM_ref4;
        die->type = v.number;
        break;
      case DW_AT_start_scope: die->has_start_scope = true; break;
      case DW_AT_ranges:
        die->has_ranges_offset = form == DW_FORM_sec_offset;
        die->ranges_offset = v.number;
        break;
      case DW_AT_encoding: die->encoding = v.number; break;
      case DW_AT_size: die->size = v.number; break;
      case DW_AT_frame_base:
        if (form == DW_FORM_exprloc)
          die->frame_base = v.bytes;
        break;
      case DW_AT_location:
        die->location = form == DW_FORM_exprloc ? v.bytes : (WasmDwarfSection){0};
        die->has_loc_offset = form == DW_FORM_sec_offset;
        die->loc_offset = v.number;
        break;
      default: break;
      }
    }
  }
  return false;
}

static bool read_wasm_local_location(WasmDwarfSection location, uint32_t *local) {
  Reader expr = {location.bytes, location.size, 0};
  uint8_t opcode, storage, end;
  return read_u8(&expr, &opcode) && opcode == DW_OP_WASM_location &&
         read_u8(&expr, &storage) && storage == 0 && read_uleb32(&expr, local) &&
         read_u8(&expr, &end) && end == DW_OP_stack_value && expr.offset == expr.size;
}

static bool visit_variable_location(WasmDwarfSection location, const WasmDwarfVariable *variable, WasmCodeSpan range,
                                     WasmDwarfVariableVisitor visit, void *context) {
  uint32_t local;
  if (read_wasm_local_location(location, &local))
    return visit(context, variable, range, local, NULL);
  if (variable->inline_location && variable->frame_local != UINT32_MAX) {
    Reader expr = {location.bytes, location.size, 0};
    uint8_t opcode;
    int32_t offset;
    if (read_u8(&expr, &opcode) && opcode == DW_OP_fbreg && read_sleb32(&expr, &offset) && expr.offset == expr.size)
      return visit(context, variable, range, variable->frame_local, &offset);
  }
  return true;
}

/* PC pairs have the same encoding in DWARF v4 range and location lists. */
static bool read_pc_range(Reader *list, WasmCodeSpan body, uint32_t *base, WasmCodeSpan *range) {
  uint32_t low, high;
  do {
    if (!read_u32(list, &low) || !read_u32(list, &high))
      return false;
    if (low == UINT32_MAX)
      *base = high;
  } while (low == UINT32_MAX);
  if (low == 0 && high == 0) {
    *range = (WasmCodeSpan){0};
    return true;
  }
  uint64_t start = (uint64_t)*base + low, end = (uint64_t)*base + high;
  if (start < body.start || end > body.end || end < start)
    return false;
  *range = (WasmCodeSpan){(uint32_t)start, (uint32_t)end};
  return true;
}

static bool read_location_range(Reader *list, WasmCodeSpan body, uint32_t *base,
                                WasmCodeSpan *range, WasmDwarfSection *location) {
  uint32_t previous_end = range->end;
  if (!read_pc_range(list, body, base, range))
    return false;
  if (range->end == 0)
    return true;
  uint16_t size;
  if (range->start < previous_end || !read_u16(list, &size) || size > list->size - list->offset)
    return false;
  *location = (WasmDwarfSection){list->bytes + list->offset, size};
  list->offset += size;
  return true;
}

static bool visit_location_in_scope(WasmDwarfSection location, WasmDwarfVariable *variable,
                                    WasmCodeSpan range, const WasmCodeSpan *scopes, size_t count,
                                    size_t *next, WasmDwarfVariableVisitor visit, void *context) {
  /* LLVM can keep a location beyond its enclosing lexical block. */
  while (*next < count && scopes[*next].start < range.end) {
    WasmCodeSpan scope = scopes[*next];
    WasmCodeSpan clipped = {range.start > scope.start ? range.start : scope.start,
                            range.end < scope.end ? range.end : scope.end};
    if (clipped.start < clipped.end) {
      if (variable->visible_from == 0)
        variable->visible_from = clipped.start;
      if (!visit_variable_location(location, variable, clipped, visit, context))
        return false;
    }
    if (scope.end > range.end)
      break;
    ++*next;
  }
  return true;
}

static bool visit_variable_locations(WasmDwarfSection locations, const DwarfVariableDie *die,
                                     uint32_t base, WasmDwarfVariable *variable,
                                     WasmDwarfVariableVisitor visit, void *context) {
  WasmCodeSpan body = variable->body;
  const WasmDwarfScope *scope = variable->scope_count == 0 ? NULL : &variable->scopes[variable->scope_count - 1];
  const WasmCodeSpan *spans = scope != NULL ? scope->ranges : &body;
  size_t span_count = scope != NULL ? scope->range_count : 1, next = 0;
  if (!die->has_loc_offset)
    return visit_location_in_scope(die->location, variable, body, spans, span_count, &next, visit, context);
  if (die->loc_offset >= locations.size)
    return true;
  Reader list = {locations.bytes, locations.size, die->loc_offset};
  Reader check = list;
  WasmCodeSpan range = {0};
  WasmDwarfSection location;
  uint32_t check_base = base;
  do {
    if (!read_location_range(&check, body, &check_base, &range, &location))
      return true;
  } while (range.end != 0);

  while (read_location_range(&list, body, &base, &range, &location) && range.end != 0)
    if (!visit_location_in_scope(location, variable, range, spans, span_count, &next, visit, context))
      return false;
  return true;
}

static WasmCodeSpan die_code_span(const DwarfVariableDie *die) {
  uint64_t end = die->absolute_high ? die->high : (uint64_t)die->low + die->high;
  if (die->has_low && die->has_high && end > die->low && end <= UINT32_MAX)
    return (WasmCodeSpan){die->low, (uint32_t)end};
  return (WasmCodeSpan){0};
}

static int compare_range_starts(const void *left, const void *right) {
  const WasmCodeSpan *a = left, *b = right;
  return (a->start > b->start) - (a->start < b->start);
}

/* Read and normalize a block's ranges before making it available to its DIEs.
 * An empty result means the block cannot be described. */
static bool read_scope_ranges(WasmDwarfSection section, const DwarfVariableDie *die, uint32_t base,
                              WasmCodeSpan body, WasmDwarfScope *scope) {
  if (!die->has_ranges_offset) {
    WasmCodeSpan span = die_code_span(die);
    if (span.end == 0 || span.start < body.start || span.end > body.end)
      return true;
    scope->ranges = malloc(sizeof(*scope->ranges));
    if (scope->ranges == NULL)
      return false;
    scope->ranges[scope->range_count++] = span;
    return true;
  }
  if (die->ranges_offset >= section.size)
    return true;
  Reader list = {section.bytes, section.size, die->ranges_offset};
  size_t capacity = 0;
  WasmCodeSpan span;
  while (read_pc_range(&list, body, &base, &span)) {
    if (span.end == 0) {
      if (scope->range_count == 0)
        break;
      qsort(scope->ranges, scope->range_count, sizeof(*scope->ranges), compare_range_starts);
      size_t count = 1;
      for (size_t i = 1; i < scope->range_count; ++i) {
        WasmCodeSpan *previous = &scope->ranges[count - 1];
        WasmCodeSpan next = scope->ranges[i];
        if (next.start > previous->end)
          scope->ranges[count++] = next;
        else if (next.end > previous->end)
          previous->end = next.end;
      }
      scope->range_count = count;
      return true;
    }
    if (span.start == span.end)
      continue;
    if (scope->range_count == capacity) {
      size_t next = capacity == 0 ? 4 : capacity * 2;
      WasmCodeSpan *grown = next > capacity && next <= SIZE_MAX / sizeof(*grown)
                               ? realloc(scope->ranges, next * sizeof(*grown)) : NULL;
      if (grown == NULL)
        return false;
      scope->ranges = grown;
      capacity = next;
    }
    scope->ranges[scope->range_count++] = span;
  }
  scope->range_count = 0;
  return true;
}

static bool scope_in_parent(const WasmDwarfScope *scope, const WasmDwarfScope *parent) {
  size_t next = 0;
  for (size_t i = 0; i < scope->range_count; ++i) {
    WasmCodeSpan span = scope->ranges[i];
    while (next < parent->range_count && parent->ranges[next].end <= span.start)
      ++next;
    if (next == parent->range_count || span.start < parent->ranges[next].start ||
        span.end > parent->ranges[next].end)
      return false;
  }
  return true;
}

static bool visit_variable_unit(const WasmDwarfInfo *info, Reader unit, size_t unit_start,
                                 Reader abbrev, WasmDwarfVariableVisitor visit, void *context) {
  size_t depth = 0, function_depth = SIZE_MAX;
  size_t first_die = unit.offset;
  uint32_t base = 0;
  uint32_t frame_local = UINT32_MAX;
  WasmCodeSpan body = {0};
  WasmDwarfScope *scopes = NULL;
  size_t scope_count = 0, capacity = 0;
  bool success = true;
  while (unit.offset < unit.size) {
    size_t die_offset = unit.offset;
    DwarfVariableDie die = {0};
    if (!read_variable_die(&unit, abbrev, info->debug_str, &die))
      break;
    if (die.tag == 0) {
      if (depth == 0)
        break;
      --depth;
      if (scope_count != 0 && depth == function_depth + scope_count)
        free(scopes[--scope_count].ranges);
      if (depth == function_depth)
        function_depth = SIZE_MAX;
      continue;
    }
    if (depth == 0) {
      if (die.tag != DW_TAG_unit || !die.children)
        break;
      base = die.has_low ? die.low : 0;
    }
    if (die.tag == DW_TAG_function && die.children && depth == 1) {
      body = die_code_span(&die);
      if (body.end != 0) {
        function_depth = depth;
        if (!read_wasm_local_location(die.frame_base, &frame_local))
          frame_local = UINT32_MAX;
      }
    }
    bool in_scope = function_depth != SIZE_MAX && depth == function_depth + 1 + scope_count;
    if (in_scope && die.tag == DW_TAG_lexical_block && die.children) {
      WasmDwarfScope block = {.die_offset = die_offset};
      if (!read_scope_ranges(info->debug_ranges, &die, base, body, &block)) {
        free(block.ranges);
        success = false;
        break;
      }
      if (block.range_count == 0 || (scope_count != 0 && !scope_in_parent(&block, &scopes[scope_count - 1]))) {
        free(block.ranges);
      } else {
        if (scope_count == capacity) {
          size_t next = capacity == 0 ? 8 : capacity * 2;
          WasmDwarfScope *grown = next > capacity && next <= SIZE_MAX / sizeof(*grown)
                                     ? realloc(scopes, next * sizeof(*grown)) : NULL;
          if (grown == NULL) {
            free(block.ranges);
            success = false;
            break;
          }
          scopes = grown;
          capacity = next;
        }
        scopes[scope_count++] = block;
      }
    }
    bool is_parameter = die.tag == DW_TAG_parameter && scope_count == 0;
    if (in_scope && (is_parameter || die.tag == DW_TAG_variable) &&
        die.name != NULL && die.has_type && !die.has_start_scope &&
        die.type >= first_die - unit_start && die.type < unit.size - unit_start) {
      Reader type = {unit.bytes, unit.size, unit_start + die.type};
      DwarfVariableDie scalar = {0};
      if (read_variable_die(&type, abbrev, info->debug_str, &scalar) && scalar.tag == DW_TAG_base_type &&
          ((scalar.size == 4 && scalar.encoding == DW_ATE_float) ||
           ((scalar.size == 4 || scalar.size == 8) &&
            (scalar.encoding == DW_ATE_signed || scalar.encoding == DW_ATE_unsigned)))) {
        WasmDwarfScalarKind kind = scalar.size == 8 ? WASM_DWARF_I64 :
                                   scalar.encoding == DW_ATE_float ? WASM_DWARF_FLOAT :
                                   scalar.encoding == DW_ATE_unsigned ? WASM_DWARF_UNSIGNED : WASM_DWARF_SIGNED;
        WasmDwarfVariable variable = {
            .body = body, .die_offset = die_offset, .name = die.name, .kind = kind,
            .is_parameter = is_parameter, .scopes = scopes, .scope_count = scope_count,
            .frame_local = frame_local, .inline_location = !die.has_loc_offset,
        };
        if (!visit_variable_locations(info->debug_loc, &die, base, &variable, visit, context)) {
          success = false;
          break;
        }
      }
    }
    if (die.children)
      ++depth;
  }
  while (scope_count != 0)
    free(scopes[--scope_count].ranges);
  free(scopes);
  return success;
}

bool wasm_dwarf_visit_variables(const WasmDwarfInfo *info, WasmDwarfVariableVisitor visit, void *context) {
  Reader units = {info->debug_info.bytes, info->debug_info.size, 0};
  while (units.offset < units.size) {
    size_t start = units.offset;
    uint32_t length, abbrev_offset;
    uint16_t version;
    uint8_t address_size;
    if (!read_u32(&units, &length) || length >= 0xfffffff0u || length > units.size - units.offset)
      break;
    Reader unit = {units.bytes, units.offset + length, units.offset};
    units.offset = unit.size;
    if (!read_u16(&unit, &version) || version != 4 || !read_u32(&unit, &abbrev_offset) ||
        !read_u8(&unit, &address_size) || address_size != 4 || abbrev_offset >= info->debug_abbrev.size)
      continue;
    Reader abbrev = {info->debug_abbrev.bytes, info->debug_abbrev.size, abbrev_offset};
    if (!visit_variable_unit(info, unit, start, abbrev, visit, context))
      return false;
  }
  return true;
}
