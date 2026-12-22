// SSDT-BAT0.dsl -- Native 8-bit NoLock Darwin-only battery/AC/LID hotpatch
// for HUAWEI MateBook 14 2024 (FLMH-XX-PCB) -- zero ECEnabler.kext dependency.
//
// Why this replaces both OEM HWEC.ECRD and ECEnabler.kext:
//   1. OEM DSDT wraps EC reads in HWEC.ECRD(RefOf(FieldUnit)) -> DerefOf(Arg0), which
//      macOS AppleACPIPlatform's ACPICA rejects (leaving BAT0._STA=0x0B / no battery).
//   2. OEM ECW1 declares 16-bit fields (B0VL..B0CT) with Global Lock (`Lock`), which
//      previously required ECEnabler.kext to split multi-byte EC reads in kernel space.
//   3. Reading a Darwin-local 8-bit `NoLock` EmbeddedControl region (`ECRB` at 0x80,
//      len 0x30) verified against OEM DSDT.aml lets native AppleACPIEC serialize every
//      byte access without ECEnabler.kext, without Global Lock, and without ECMT mutexes.
//
// Exact byte offsets verified from acpi/out/dump/DSDT.aml (HWEC.ECW1):
//   0x80 (off 0x00): LDET[0], LDST[1]
//   0x81 (off 0x01): EPWS (8)
//   0x82 (off 0x02): EB0S (8)
//   0x92 (off 0x12): B0VL (16)   0x94 (off 0x14): B0RC (16)
//   0x96 (off 0x16): B0FC (16)   0x98 (off 0x18): B0ST (16)
//   0x9A (off 0x1A): B0CC (16)   0xA2 (off 0x22): B0DC (16)
//   0xA4 (off 0x24): B0DV (16)   0xAA (off 0x2A): B0CT (16)
//
// This SSDT runs ONLY under _OSI("Darwin") (Windows 11 transparently falls through to
// XSTA/XBIX/XBST/XPSR/XLID require scoped OEM method renames before use).

DefinitionBlock ("", "SSDT", 2, "FLMH", "BAT0FIX", 0x00002001)
{
    External (_SB_.PC00.LPCB.HWEC, DeviceObj)
    External (_SB_.PC00.LPCB.HWEC.ECAV, IntObj)
    External (_SB_.PC00.LPCB.HWEC.XLID, MethodObj)
    External (_SB_.PC00.LPCB.HWEC.BAT0, DeviceObj)
    External (_SB_.PC00.LPCB.HWEC.BAT0.DVOT, IntObj)
    External (_SB_.PC00.LPCB.HWEC.BAT0.XSTA, MethodObj)
    External (_SB_.PC00.LPCB.HWEC.BAT0.XBIX, MethodObj)
    External (_SB_.PC00.LPCB.HWEC.BAT0.XBST, MethodObj)
    External (_SB_.AC0_, DeviceObj)
    External (_SB_.AC0_.XPSR, MethodObj)

    Scope (\_SB.PC00.LPCB.HWEC)
    {
        OperationRegion (ECRB, EmbeddedControl, 0x80, 0x30)
        Field (ECRB, ByteAcc, NoLock, Preserve)
        {
            LDE8,   1,
            LDS8,   1,
            Offset (0x01),
            EPW8,   8,
            EB08,   8,
            Offset (0x12),
            VL00,   8,
            VL01,   8,
            RC00,   8,
            RC01,   8,
            FC00,   8,
            FC01,   8,
            ST00,   8,
            ST01,   8,
            CC00,   8,
            CC01,   8,
            Offset (0x22),
            DC00,   8,
            DC01,   8,
            DV00,   8,
            DV01,   8,
            Offset (0x2A),
            CT00,   8,
            CT01,   8
        }

        Method (LIDV, 0, Serialized)
        {
            If (!_OSI ("Darwin"))
            {
                If (CondRefOf (XLID))
                {
                    Return (XLID ())
                }
                Return (One)
            }

            If (ECAV)
            {
                If ((LDS8 == Zero))
                {
                    Return (Zero)
                }
                Return (One)
            }

            // Default lid open before AppleACPIEC attaches
            Return (One)
        }
    }

    Scope (\_SB.AC0)
    {
        Method (_PSR, 0, NotSerialized)
        {
            If (!_OSI ("Darwin"))
            {
                If (CondRefOf (XPSR))
                {
                    Return (XPSR ())
                }
                Return (One)
            }

            If (\_SB.PC00.LPCB.HWEC.ECAV)
            {
                Return ((\_SB.PC00.LPCB.HWEC.EPW8 & One))
            }

            Return (One)
        }
    }

    Scope (\_SB.PC00.LPCB.HWEC.BAT0)
    {
        Method (B1B2, 2, NotSerialized)
        {
            Return ((Arg0 | (Arg1 << 0x08)))
        }

        Method (_STA, 0, NotSerialized)
        {
            If (!_OSI ("Darwin"))
            {
                If (CondRefOf (XSTA))
                {
                    Return (XSTA ())
                }
                Return (0x1F)
            }

            If (\_SB.PC00.LPCB.HWEC.ECAV)
            {
                If ((\_SB.PC00.LPCB.HWEC.EPW8 & 0x02))
                {
                    Return (0x1F)
                }
                Return (0x0B)
            }

            // Built-in non-removable battery: report present before AppleACPIEC attaches
            Return (0x1F)
        }

        Method (XATW, 2, NotSerialized)
        {
            // Convert mAh (Arg0) to mWh using design voltage mV (Arg1)
            Local0 = (Arg0 * Arg1)
            Local1 = (Local0 / 0x03E8)
            Return (Local1)
        }

        Method (_BIX, 0, Serialized)
        {
            If (!_OSI ("Darwin"))
            {
                If (CondRefOf (XBIX))
                {
                    Return (XBIX ())
                }
            }

            Name (BPK1, Package (0x15)
            {
                One,
                Zero,
                0xFFFFFFFF,
                0xFFFFFFFF,
                One,
                0xFFFFFFFF,
                Zero,
                Zero,
                0x64,
                0x00017318,
                Zero,
                Zero,
                Zero,
                Zero,
                0x0100,
                0x40,
                "FLMH-BAT",
                "00000001",
                "LION",
                "HUAWEI",
                Zero
            })

            If (\_SB.PC00.LPCB.HWEC.ECAV)
            {
                Local1 = B1B2 (\_SB.PC00.LPCB.HWEC.DV00, \_SB.PC00.LPCB.HWEC.DV01)
                Local2 = B1B2 (\_SB.PC00.LPCB.HWEC.DC00, \_SB.PC00.LPCB.HWEC.DC01)
                Local3 = B1B2 (\_SB.PC00.LPCB.HWEC.FC00, \_SB.PC00.LPCB.HWEC.FC01)
                Local4 = B1B2 (\_SB.PC00.LPCB.HWEC.CT00, \_SB.PC00.LPCB.HWEC.CT01)

                If ((Local1 && (Local2 && Local3)))
                {
                    DVOT = Local1
                    Local5 = XATW (Local2, Local1)
                    Local6 = XATW (Local3, Local1)
                    BPK1 [0x02] = Local5
                    BPK1 [0x03] = Local6
                    BPK1 [0x05] = Local1
                    BPK1 [0x06] = ((Local6 * 0x0A) / 0x64)
                    BPK1 [0x07] = ((Local6 * 0x02) / 0x64)
                    BPK1 [0x08] = Local4
                    BPK1 [0x0A] = 0x251C
                    BPK1 [0x0B] = 0x0320
                }
            }

            Return (BPK1)
        }

        Method (_BST, 0, Serialized)
        {
            If (!_OSI ("Darwin"))
            {
                If (CondRefOf (XBST))
                {
                    Return (XBST ())
                }
            }

            Name (PKG1, Package (0x04)
            {
                0xFFFFFFFF,
                0xFFFFFFFF,
                0xFFFFFFFF,
                0xFFFFFFFF
            })

            If (\_SB.PC00.LPCB.HWEC.ECAV)
            {
                Local1 = B1B2 (\_SB.PC00.LPCB.HWEC.ST00, \_SB.PC00.LPCB.HWEC.ST01)
                Local2 = B1B2 (\_SB.PC00.LPCB.HWEC.CC00, \_SB.PC00.LPCB.HWEC.CC01)
                Local3 = B1B2 (\_SB.PC00.LPCB.HWEC.RC00, \_SB.PC00.LPCB.HWEC.RC01)
                Local4 = B1B2 (\_SB.PC00.LPCB.HWEC.VL00, \_SB.PC00.LPCB.HWEC.VL01)
                Local5 = \_SB.PC00.LPCB.HWEC.EB08
                Local6 = \_SB.PC00.LPCB.HWEC.EPW8
                Local7 = B1B2 (\_SB.PC00.LPCB.HWEC.DV00, \_SB.PC00.LPCB.HWEC.DV01)

                If ((Local7 == Zero))
                {
                    Local7 = DVOT
                }
                Else
                {
                    DVOT = Local7
                }

                // Battery state bitmask: 0x01=discharging, 0x02=charging, 0x04=critical
                Local0 = Zero
                If ((Local6 & One))
                {
                    If (((Local5 & 0x02) && ((0x40 & Local1) == Zero)))
                    {
                        Local0 |= 0x02
                    }
                    ElseIf (((0x40 & Local1) && (0x8000 & Local2)))
                    {
                        Local0 |= One
                    }
                }
                Else
                {
                    Local0 |= One
                }

                If ((0x0300 & Local1))
                {
                    Local0 |= 0x04
                }

                // Signed 16-bit current magnitude
                If ((Local2 >= 0x8000))
                {
                    Local2 = (0xFFFF - Local2)
                    Local2 += One
                }

                // Avoid macOS AC DarkWake storm (S0ixStandby BATTERY-FULL): Huawei EC stops
                // charging ~1-2% below B0FC (e.g. 4422/4490 mAh) leaving FullyCharged=No.
                // When on AC and neither charging nor discharging within 3% of B0FC, clamp
                // remaining capacity to B0FC so SMCBatteryManager reports FullyCharged=Yes.
                If (((Local6 & One) && ((Local0 & 0x03) == Zero)))
                {
                    Local5 = B1B2 (\_SB.PC00.LPCB.HWEC.FC00, \_SB.PC00.LPCB.HWEC.FC01)
                    If (((Local5 > Zero) && (Local3 < Local5)))
                    {
                        If (((Local3 * 0x64) >= (Local5 * 0x61)))
                        {
                            Local3 = Local5
                        }
                    }
                }

                PKG1 [Zero] = Local0
                PKG1 [One] = XATW (Local2, Local7)
                PKG1 [0x02] = XATW (Local3, Local7)
                PKG1 [0x03] = Local4
            }

            Return (PKG1)
        }
    }
}
