#ifndef GUARD_3DS_SAVE_H
#define GUARD_3DS_SAVE_H

#include <stdbool.h>
#include <stdint.h>

/* data into mirror[offset..] at once, and queued for the file at path (whose
 * first mirrorSize bytes mirror holds; up to trailerMax more are kept). FALSE:
 * not queued, or an earlier queued write failed (the save is reported failed). */
bool CtrSave_Write(const char *path, uint8_t *mirror, uint32_t mirrorSize, uint32_t trailerMax,
                   uint32_t offset, const void *data, uint32_t size);
/* Every queued write on the card, the file closed. */
void CtrSave_Drain(void);

#endif
