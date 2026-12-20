package server

import (
	"math"
	"math/bits"

	"hkframework/battle/protocol"
)

const interestCellSize = 32.0
const interestHeadingCount = 16

type interestView struct {
	cell    [2]float64
	heading int
}

func interestCell(position [3]float32) [2]float64 {
	return [2]float64{math.Floor(float64(position[0]) / interestCellSize), math.Floor(float64(position[2]) / interestCellSize)}
}

type interestSlots [(protocol.MaxWireSlots + 63) / 64]uint64

func (slots *interestSlots) add(slot byte) {
	slots[slot/64] |= uint64(1) << (slot % 64)
}

// Occupied XZ cells share authoritative positions across all observers in one delivery pass.
// Empty space costs no iterations, including for a cone without a distance limit.
type interestGrid struct {
	cells     map[[2]float64]interestSlots
	views     map[interestView]interestSlots
	bounds    interestBounds
	positions [protocol.MaxWireSlots][3]float32
	active    interestSlots
}

func (server *Server) buildInterestGrid(ids []uint32) *interestGrid {
	grid := &server.interestGrid
	if grid.cells == nil {
		grid.cells = make(map[[2]float64]interestSlots)
		grid.views = make(map[interestView]interestSlots)
	}
	clear(grid.cells)
	clear(grid.views)
	grid.bounds = server.interest.gridExit
	grid.active = interestSlots{}
	for _, id := range ids {
		slot := server.slotByClient[id]
		position := server.players[id].motion.Position
		cell := interestCell(position)
		members := grid.cells[cell]
		members.add(slot)
		grid.cells[cell] = members
		grid.positions[slot] = position
		grid.active.add(slot)
	}
	return grid
}

// Use the entire cell for the broad phase. A center-only angle check would miss targets
// on the cone edge. For obtuse half-angles the negative cosine needs the farthest corner.
func (bounds interestBounds) overlapsCell(dx, dz, forwardX, forwardZ float64) bool {
	// Both the observer and the target can move half a cell from their centers.
	const margin = interestCellSize
	x := math.Max(math.Abs(dx)-margin, 0)
	z := math.Max(math.Abs(dz)-margin, 0)
	minSquared := x*x + z*z
	if minSquared <= bounds.nearSquared {
		return true
	}
	if minSquared > bounds.farSquared {
		return false
	}
	distanceSquared := minSquared
	if bounds.minCosine < 0 {
		x, z = math.Abs(dx)+margin, math.Abs(dz)+margin
		distanceSquared = x*x + z*z
	}
	maxDot := dx*forwardX + dz*forwardZ + margin*(math.Abs(forwardX)+math.Abs(forwardZ))
	return maxDot >= bounds.minCosine*math.Sqrt(distanceSquared)
}

// Share a conservative candidate set across observers in the same cell and heading
// sector. Each observer still applies their exact yaw, distance and visibility history.
func (grid *interestGrid) viewSlots(origin [3]float32, yaw float64) interestSlots {
	const sectorDegrees = 360.0 / interestHeadingCount
	heading := int(math.Round(math.Mod(yaw, 360)/sectorDegrees)) & (interestHeadingCount - 1)
	view := interestView{cell: interestCell(origin), heading: heading}
	if slots, found := grid.views[view]; found {
		return slots
	}
	forwardX, forwardZ := math.Sincos(float64(heading) * sectorDegrees * (math.Pi / 180))
	var slots interestSlots
	for cell, members := range grid.cells {
		dx := (cell[0] - view.cell[0]) * interestCellSize
		dz := (cell[1] - view.cell[1]) * interestCellSize
		if grid.bounds.overlapsCell(dx, dz, forwardX, forwardZ) {
			for i, group := range members {
				slots[i] |= group
			}
		}
	}
	grid.views[view] = slots
	return slots
}

func (grid *interestGrid) candidates(out []byte, origin [3]float32, yaw float64, retained []byte) []byte {
	slots := grid.viewSlots(origin, yaw)
	// A previously visible target can linger even after leaving every matching cell.
	for _, slot := range retained {
		slots.add(slot)
	}
	for i, group := range slots {
		for live := group & grid.active[i]; live != 0; live &= live - 1 {
			out = append(out, byte(64*i+bits.TrailingZeros64(live)))
		}
	}
	return out
}
