#pragma once
#include <stdint.h>
uint32_t fmt_bytes(uint32_t dxgi_format);          /* per pixel, or per 4x4 block for BC formats */
int fmt_is_bc(uint32_t dxgi_format);
uint32_t fmt_row_bytes(uint32_t dxgi_format, uint32_t width);
uint32_t fmt_rows(uint32_t dxgi_format, uint32_t height);
