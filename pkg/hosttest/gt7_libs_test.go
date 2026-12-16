// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import "testing"

// TestConvertKeycode runs testdata/convert_keycode/main.c: characters of keycodes on Latin and
// Korean layouts and the checks of sceConvertKeycodeGetCharacter.
func TestConvertKeycode(t *testing.T) {
	bin := buildHostCFlags(t, "convert_keycode", []string{kernelInclude},
		"../runtime/modules/libSceConvertKeycode/ps4_convert_keycode.c")
	runHostCases(t, bin, []string{"chars", "errors"})
}

// TestUsbStorageDialog runs testdata/usb_storage_dialog/main.c: the checks and the state machine
// of libSceUsbStorageDialog.
func TestUsbStorageDialog(t *testing.T) {
	bin := buildHostCFlags(t, "usb_storage_dialog",
		[]string{kernelInclude, userServiceInclude, "-I../runtime/modules/libSceMsgDialog"},
		"../runtime/modules/libSceUsbStorageDialog/ps4_usb_storage_dialog.c")
	runHostCases(t, bin, []string{"flow", "checks"})
}

// TestContentExport runs testdata/content_export/main.c: export sessions and FromData writing
// the content a guest callback hands over to a real file.
func TestContentExport(t *testing.T) {
	bin := buildHostCFlags(t, "content_export", []string{kernelInclude},
		"../runtime/modules/libSceContentExport/ps4_content_export.c",
		"../runtime/kernel/vfs/ps4_vfs.c",
		"../runtime/kernel/vfs/ps4_pak.c",
		"../runtime/kernel/vfs/ps4_datx.c",
		"../runtime/core/ps4_os.c",
	)
	runHostCases(t, bin, []string{"export", "refused"})
}
