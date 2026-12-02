#ifndef ZENITH_SD_EXPORT_H
#define ZENITH_SD_EXPORT_H

#include <stdbool.h>

/* Receive may run inside a disk wait. Poll runs only from the main loop. */
bool SdExport_Request(const char *command);
void SdExport_Poll(void);

#endif
