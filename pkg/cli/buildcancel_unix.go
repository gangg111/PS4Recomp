// SPDX-License-Identifier: GPL-2.0-or-later

//go:build !windows

package cli

import (
	"context"
	"os"
	"os/exec"
	"os/signal"
	"syscall"
	"time"
)

// buildSignalContext returns a context that is cancelled on SIGINT or SIGTERM, and the
// function that stops the signal notifier (restoring the default action).
func buildSignalContext() (context.Context, context.CancelFunc) {
	return signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
}

// groupCommand is exec.CommandContext for a build child (ninja, clang): the child runs in
// a process group of its own, and when ctx ends the whole group, the child and everything
// it started, gets SIGTERM and, after groupKillDelay, SIGKILL. SIGTERM comes first so that
// ninja and clang remove the outputs they were writing; a truncated object file would
// otherwise look up to date to the next build.
func groupCommand(ctx context.Context, name string, args ...string) *exec.Cmd {
	cmd := exec.CommandContext(ctx, name, args...)
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	cmd.Cancel = func() error {
		pgid := cmd.Process.Pid
		// ESRCH once the group has exited after SIGTERM is expected, so the result is not needed.
		time.AfterFunc(groupKillDelay, func() { _ = syscall.Kill(-pgid, syscall.SIGKILL) })
		return syscall.Kill(-pgid, syscall.SIGTERM)
	}
	cmd.WaitDelay = groupKillDelay + time.Second
	return cmd
}
