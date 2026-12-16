// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef PS4_USB_STORAGE_DIALOG_H
#define PS4_USB_STORAGE_DIALOG_H

#include "recomp_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

void shim_sceUsbStorageDialogInitialize(GuestContext *ctx);
void shim_sceUsbStorageDialogOpen(GuestContext *ctx);
void shim_sceUsbStorageDialogGetStatus(GuestContext *ctx);
void shim_sceUsbStorageDialogUpdateStatus(GuestContext *ctx);
void shim_sceUsbStorageDialogGetResult(GuestContext *ctx);
void shim_sceUsbStorageDialogClose(GuestContext *ctx);
void shim_sceUsbStorageDialogTerminate(GuestContext *ctx);

#ifdef __cplusplus
}
#endif

#endif // PS4_USB_STORAGE_DIALOG_H
