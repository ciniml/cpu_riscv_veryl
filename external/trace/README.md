# external/trace — EasyCDR trace link (vendored)

Copy of the TX-side RTL of `rtl/trace` from fpga_samples (commit 56df44f, plus the
`trace_afifo` constant-width fix of the fpga_samples `cpu_trace` branch), the
8b10b link layer used by the CPU trace output (`doc/cpu_trace.md`):

- `easycdr_trace_tx` (+ `trace_frontend`, `trace_link_tx`, `trace_afifo`, `trace_cdc`):
  the generic change-record trace core (phase-1 scaffolding of the CPU trace)
- `easycdr_trace_tx_core` (`tx_link_core.veryl`): K28.5 comma framing, K28.3 idle
  fill and the 8b10b encoder — the link layer under the CPU trace format
- `trace_rx_decoder`: receiver-side record decoder, used by loopback tests
- `rvt_decoder`, `rvt_ram`, `rvt_hist`, `rvt_stats` (fpga_samples `cpu_trace` branch, rvt_decoder 95c2883, others c717b31):
  RVT CPU trace decoder and statistics, used by the 25K trace viewer
  (`RvtView`, `eda/trace_viewer_25k`)

The 8b10b encoder / decoder (`displayport_encoder_8b10b` / `displayport_decoder_8b10b`,
referenced as `$sv::`) are vendored separately in `external/displayport_8b10b/`
(project name `displayport`, `reset_type = sync_low`, as upstream).
One local change: `tx_link_core.veryl` instantiates the encoder as
`displayport::encoder_8b10b` (a Veryl dependency declared in `Veryl.toml`) instead
of `$sv::displayport_encoder_8b10b`, so that `veryl build` puts it into the file
list. Otherwise do not edit here; change upstream and re-copy.
