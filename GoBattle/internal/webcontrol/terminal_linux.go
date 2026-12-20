//go:build linux

package webcontrol

import (
	"errors"
	"os"
	"os/exec"
	"os/user"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"

	"github.com/creack/pty"
)

type terminalShell struct {
	file *os.File
	cmd  *exec.Cmd
	once sync.Once
}

func terminalSupported(directory string) error {
	if os.Geteuid() == 0 {
		return errors.New("terminal must never run as root")
	}
	if !filepath.IsAbs(directory) {
		return errors.New("terminal directory must be absolute")
	}
	info, err := os.Stat(directory)
	if err != nil || !info.IsDir() {
		return errors.New("terminal directory unavailable")
	}
	return nil
}
func openShell(directory string) (*terminalShell, error) {
	if err := terminalSupported(directory); err != nil {
		return nil, err
	}
	u, err := user.Current()
	if err != nil {
		return nil, err
	}
	cmd := exec.Command("/bin/bash", "--noprofile", "--norc", "-i")
	cmd.Dir = directory
	// Do not inherit admin credentials, cloud keys, agents or server environment.
	cmd.Env = []string{"TERM=xterm-256color", "LANG=C.UTF-8", "PATH=/usr/local/bin:/usr/bin:/bin", "HOME=" + u.HomeDir, "USER=" + u.Username, "LOGNAME=" + u.Username, "SHELL=/bin/bash", "HISTFILE=/dev/null", "HISTSIZE=0"}
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGKILL}
	file, err := pty.StartWithSize(cmd, &pty.Winsize{Cols: 90, Rows: 24})
	if err != nil {
		return nil, err
	}
	return &terminalShell{file: file, cmd: cmd}, nil
}
func (s *terminalShell) uid() int                   { return os.Geteuid() }
func (s *terminalShell) read(b []byte) (int, error) { return s.file.Read(b) }
func (s *terminalShell) write(b []byte) error {
	for len(b) > 0 {
		n, err := s.file.Write(b)
		if err != nil {
			return err
		}
		if n == 0 {
			return errors.New("PTY write made no progress")
		}
		b = b[n:]
	}
	return nil
}
func (s *terminalShell) resize(cols, rows uint16) error {
	return pty.Setsize(s.file, &pty.Winsize{Cols: cols, Rows: rows})
}
func (s *terminalShell) close() {
	s.once.Do(func() {
		// Kill processes still in this PTY's session, including foreground jobs in a
		// different process group. Deliberate setsid/daemon escape requires OS cgroups.
		entries, _ := os.ReadDir("/proc")
		for _, entry := range entries {
			pid, err := strconv.Atoi(entry.Name())
			if err != nil {
				continue
			}
			data, err := os.ReadFile("/proc/" + entry.Name() + "/stat")
			if err != nil {
				continue
			}
			end := strings.LastIndex(string(data), ")")
			if end < 0 {
				continue
			}
			fields := strings.Fields(string(data[end+1:]))
			if len(fields) < 4 {
				continue
			}
			sid, _ := strconv.Atoi(fields[3])
			if sid == s.cmd.Process.Pid {
				_ = syscall.Kill(pid, syscall.SIGKILL)
			}
		}
		_ = syscall.Kill(-s.cmd.Process.Pid, syscall.SIGKILL)
		_ = s.cmd.Process.Kill()
		_ = s.file.Close()
		_ = s.cmd.Wait()
	})
}
