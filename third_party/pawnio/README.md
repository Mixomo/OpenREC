# PawnIO modules

`IntelMSR.bin` and `AMDFamily17.bin` come from **PawnIO.Modules 0.2.12**
(https://github.com/namazso/PawnIO.Modules/releases, `release_0_2_12.zip`,
SHA-256 `09698897CE19B92F1043A2E322CFCF0B1FE823E0B576971B178A65244FB0AF9D`).

They are © namazso, licensed under the GNU LGPL 2.1 or later (see `COPYING`). The matching sources
are `IntelMSR.p` and `AMDFamily17.p`. OpenRec embeds the unmodified binaries as resources and only
calls their read functions (`ioctl_read_msr`, `ioctl_read_smn`).

The PawnIO driver itself is not bundled: install it from https://pawnio.eu/ (OpenRec links to the
official installer).
