//go:build windows

package cli

import (
	"context"
	"errors"
	"os"
	"os/exec"
	"os/signal"
	"time"
)

var errBuildCancelled = errors.New("build cancelled")

const groupKillDelay = 5 * time.Second

func buildSignalContext() (context.Context, context.CancelFunc) {
	return signal.NotifyContext(context.Background(), os.Interrupt)
}

func groupCommand(ctx context.Context, name string, args ...string) *exec.Cmd {
	cmd := exec.CommandContext(ctx, name, args...)
	cmd.Cancel = func() error {
		if cmd.Process == nil {
			return nil
		}
		return cmd.Process.Kill()
	}
	cmd.WaitDelay = groupKillDelay + time.Second
	return cmd
}

func cancelledOr(ctx context.Context, err error) error {
	if ctx.Err() != nil {
		return errBuildCancelled
	}
	return err
}
