#ifndef GUARD_3DS_SAVE_IMPORT_H
#define GUARD_3DS_SAVE_IMPORT_H

/* A Heart & Soul GBA save (128 KiB flash) in `flash`, converted in place into
 * the port's layout; TRUE if it was one (3ds_save_import.c). */
bool32 CtrSaveImport_FromGba(u8 *flash, u32 flashSize);

#endif
