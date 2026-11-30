#include "onenb.h"

#include <stddef.h>
#include <stdio.h>

int main(void)
{
    if (sizeof(onenb_header_t) != 64 ||
        offsetof(onenb_header_t, header_crc32) != 60 ||
        sizeof(onenb_sec_entry_t) != 16 ||
        sizeof(onenb_reloc_t) != 8 ||
        sizeof(onenb_sym_t) != 12) {
        fputs("OneNB ABI layout mismatch\n", stderr);
        return 1;
    }
    return 0;
}
