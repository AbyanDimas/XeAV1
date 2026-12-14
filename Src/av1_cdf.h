#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { XEAV1_CDF_TABLE_BYTES = 16384 };

/* Fill dst (at least XEAV1_CDF_TABLE_BYTES) with Gen12 AVP hardware CDF tables for q_ctx (0..3). */
void xeav1_fill_default_cdf(uint16_t *dst, uint8_t q_ctx);

#ifdef __cplusplus
}
#endif
