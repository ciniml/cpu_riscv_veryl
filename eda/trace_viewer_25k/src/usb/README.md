# Vendored USB 2.0 device core (generated SystemVerilog)

From fpga_samples commit 47f1bdd (usb_phy*.sv and usb_phy_gowin_sl.v: ade767c, cpu_trace worktree): `rtl/usb` (UsbDevice, UsbSie, UsbPhy, UsbPhyRx/Tx,
UsbDescriptorRom, usb_pkg) and `rtl/oscdr` (OsCdr, BitGearbox), generated with `veryl build`
there, plus `rtl/usb/gowin/usb_phy_gowin_sl.v` (Gowin "Single LVDS" front end, `CMP1=1` = the
7-pin Pmod USB HS Single board, eda/pmod_usb_hs). PLLs `../tangprimer25k/pll_usb.v` (50 -> 60 MHz)
and `pll_hs960.v` (60 -> 960 / 480 MHz) come from eda/usb_device and eda/slogic16u3_usb2.
Do not edit here; change upstream, regenerate and re-copy.
