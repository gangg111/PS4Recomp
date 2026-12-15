// SPDX-License-Identifier: GPL-2.0-or-later

//go:build windows

package cli

import (
	"context"
	"os/exec"
	"strconv"
	"strings"
	"testing"
	"time"
)

// childPids returns the pids of the processes whose parent is pid.
func childPids(t *testing.T, pid int) []int {
	t.Helper()
	out, err := exec.Command("powershell", "-NoProfile", "-Command",
		"(Get-CimInstance Win32_Process -Filter 'ParentProcessId="+strconv.Itoa(pid)+"').ProcessId").Output()
	if err != nil {
		t.Fatal(err)
	}
	var pids []int
	for _, f := range strings.Fields(string(out)) {
		p, err := strconv.Atoi(f)
		if err != nil {
			t.Fatal(err)
		}
		pids = append(pids, p)
	}
	return pids
}

// alive reports whether process pid still runs.
func alive(t *testing.T, pid int) bool {
	t.Helper()
	out, err := exec.Command("tasklist", "/FI", "PID eq "+strconv.Itoa(pid), "/NH").Output()
	if err != nil {
		t.Fatal(err)
	}
	return strings.Contains(string(out), " "+strconv.Itoa(pid)+" ")
}

// A cancel stops the build child and what it started: cmd.exe and its ping grandchild.
func TestGroupCommandCancelStopsProcessTree(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	cmd := groupCommand(ctx, "cmd", "/c", "ping -n 60 127.0.0.1 > nul")
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	var grandchildren []int
	for deadline := time.Now().Add(10 * time.Second); len(grandchildren) == 0 && time.Now().Before(deadline); time.Sleep(50 * time.Millisecond) {
		grandchildren = childPids(t, cmd.Process.Pid)
	}
	if len(grandchildren) == 0 {
		t.Fatal("the child did not start its grandchild")
	}
	start := time.Now()
	cancel()
	_ = cmd.Wait()
	if waited := time.Since(start); waited > groupKillDelay+2*time.Second {
		t.Errorf("Wait took %v after the cancel", waited)
	}
	for deadline := time.Now().Add(groupKillDelay + 2*time.Second); time.Now().Before(deadline); time.Sleep(100 * time.Millisecond) {
		if !alive(t, grandchildren[0]) {
			return
		}
	}
	_ = exec.Command("taskkill", "/F", "/PID", strconv.Itoa(grandchildren[0])).Run()
	t.Errorf("grandchild %d still runs after the cancel", grandchildren[0])
}
