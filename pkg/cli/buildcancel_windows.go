// SPDX-License-Identifier: GPL-2.0-or-later

//go:build windows

package cli

import (
	"context"
	"os"
	"os/exec"
	"os/signal"
	"strconv"
	"syscall"
	"time"
)

// procGenerateConsoleCtrlEvent sends a console control event to a process group.
var procGenerateConsoleCtrlEvent = syscall.NewLazyDLL("kernel32.dll").NewProc("GenerateConsoleCtrlEvent")

const ctrlBreakEvent = 1 // CTRL_BREAK_EVENT

// buildSignalContext returns a context that is cancelled on Ctrl+C or Ctrl+Break (both arrive
// as os.Interrupt), and the function that stops the signal notifier.
func buildSignalContext() (context.Context, context.CancelFunc) {
	return signal.NotifyContext(context.Background(), os.Interrupt)
}

// groupCommand is exec.CommandContext for a build child (ninja, clang): the child runs in a
// console process group of its own, and when ctx ends the group gets CTRL_BREAK_EVENT and,
// after groupKillDelay, the whole process tree is killed with taskkill /T /F. The break comes
// first so that ninja and clang remove the outputs they were writing, as SIGTERM does on Unix.
func groupCommand(ctx context.Context, name string, args ...string) *exec.Cmd {
	cmd := exec.CommandContext(ctx, name, args...)
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: syscall.CREATE_NEW_PROCESS_GROUP}
	cmd.Cancel = func() error {
		pid := cmd.Process.Pid
		pidArg := strconv.Itoa(pid)
		// taskkill fails once the tree has exited after the break, so its result is not needed.
		time.AfterFunc(groupKillDelay, func() { _ = exec.Command("taskkill", "/T", "/F", "/PID", pidArg).Run() })
		if r, _, err := procGenerateConsoleCtrlEvent.Call(ctrlBreakEvent, uintptr(pid)); r == 0 {
			return err
		}
		return nil
	}
	cmd.WaitDelay = groupKillDelay + time.Second
	return cmd
}
