// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"context"
	"errors"
	"time"
)

// errBuildCancelled ends a build stopped by SIGINT or SIGTERM; with --json it is reported
// as error code "cancelled".
var errBuildCancelled = errors.New("build cancelled")

// groupKillDelay is how long the process group of a cancelled child has after the polite stop
// request (SIGTERM, or CTRL_BREAK_EVENT on Windows) before it is killed.
const groupKillDelay = 5 * time.Second

// cancelledOr returns errBuildCancelled when ctx has ended and err otherwise: the error of
// a child killed by a cancel is the cancel.
func cancelledOr(ctx context.Context, err error) error {
	if ctx.Err() != nil {
		return errBuildCancelled
	}
	return err
}
