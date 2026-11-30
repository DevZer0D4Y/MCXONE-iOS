/* DXGI format properties (bytes per element, block size). */
#include "gfx_format.h"

uint32_t fmt_bytes(uint32_t f)
{
    switch (f) {
    case 1: case 2: case 3: case 4: return 16;                       /* R32G32B32A32 */
    case 5: case 6: case 7: case 8: return 12;                       /* R32G32B32 */
    case 9: case 10: case 11: case 12: case 13: case 14: case 15: case 16: case 17: case 18: case 19: case 20: case 21: case 22: return 8;
    case 23: case 24: case 25: case 26: case 27: case 28: case 29: case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37:
    case 38: case 39: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47: return 4;
    case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 55: case 56: case 57: case 58: case 59: return 2;
    case 60: case 61: case 62: case 63: case 64: case 65: return 1;
    case 67: case 68: case 69: return 4;
    case 70: case 71: case 72: return 8;                              /* BC1 (per 4x4 block) */
    case 73: case 74: case 75: case 76: case 77: case 78: return 16;  /* BC2/BC3 */
    case 79: case 80: case 81: return 8;                              /* BC4 */
    case 82: case 83: case 84: return 16;                             /* BC5 */
    case 85: case 86: return 2;                                       /* B5G6R5 / B5G5R5A1 */
    case 87: case 88: case 89: case 90: case 91: case 92: case 93: return 4;
    case 94: case 95: case 96: case 97: case 98: case 99: return 16;  /* BC6H / BC7 */
    case 115: return 2;                                               /* B4G4R4A4 */
    default: return 4;
    }
}
int fmt_is_bc(uint32_t f) { return (f >= 70 && f <= 84) || (f >= 94 && f <= 99); }
uint32_t fmt_row_bytes(uint32_t f, uint32_t w) { return fmt_is_bc(f) ? ((w + 3) / 4) * fmt_bytes(f) : w * fmt_bytes(f); }
uint32_t fmt_rows(uint32_t f, uint32_t h) { return fmt_is_bc(f) ? (h + 3) / 4 : h; }
