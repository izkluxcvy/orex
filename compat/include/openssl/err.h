#pragma once

unsigned long ERR_get_error(void);
const char *ERR_reason_error_string(unsigned long e);
#define ERR_load_BN_strings()     ((void)0)
#define ERR_load_crypto_strings() ((void)0)
