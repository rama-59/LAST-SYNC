package server

// CPU percent uses one logical core as 100%. Guest CPU uses all guest vCPUs as 100%.
type processLoad struct {
	CPU        *float64 `json:"cpu_pct,omitempty"`
	RSS        uint64   `json:"rss_bytes,omitempty"`
	GuestCPU   *float64 `json:"guest_cpu_pct,omitempty"`
	GuestUsed  uint64   `json:"guest_used_bytes,omitempty"`
	GuestTotal uint64   `json:"guest_total_bytes,omitempty"`
}
