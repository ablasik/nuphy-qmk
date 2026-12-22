/* Shared stub nvm_dynamic_keymap.h for host executor tests. */
#pragma once
#include <stdint.h>

uint32_t nvm_dynamic_keymap_macro_size(void);
void     nvm_dynamic_keymap_macro_read_buffer(uint32_t offset, uint32_t size, uint8_t *data);
