//go:build !linux

package server

import "context"

func (server *Server) sampleProcessLoad(context.Context) {}
