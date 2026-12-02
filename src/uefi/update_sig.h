#ifndef FINTE_UPDATE_SIG_H
#define FINTE_UPDATE_SIG_H

#include <stdint.h>

/* Verify a PKCS#1 v1.5 RSA-2048 SHA-256 signature over data. */
int finte_update_verify(const void *data, uint32_t len,
                        const uint8_t signature[256]);

#endif
