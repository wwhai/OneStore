#ifndef OS_ONENB_RELOC_H
#define OS_ONENB_RELOC_H

#include "onenb.h"

typedef struct {
    uint8_t *data;
    size_t size;
    uintptr_t address;
} os_nb_reloc_section_t;

/* Operates on staging buffers; discard them if any relocation fails. */
os_err_t os_nb_relocate(onenb_arch_t arch, os_nb_reloc_section_t sections[4],
                        const uintptr_t *imports, size_t import_count,
                        const uint8_t *records, size_t records_size);

#endif
