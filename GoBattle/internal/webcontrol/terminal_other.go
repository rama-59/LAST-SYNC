//go:build !linux

package webcontrol

import "errors"

type terminalShell struct{}

func terminalSupported(string) error {
	return errors.New("interactive terminal requires Linux; disabled on this platform")
}
func openShell(string) (*terminalShell, error)     { return nil, terminalSupported("") }
func (*terminalShell) uid() int                    { return -1 }
func (*terminalShell) read([]byte) (int, error)    { return 0, terminalSupported("") }
func (*terminalShell) write([]byte) error          { return terminalSupported("") }
func (*terminalShell) resize(uint16, uint16) error { return terminalSupported("") }
func (*terminalShell) close()                      {}
