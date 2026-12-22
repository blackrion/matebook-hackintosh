// FLMH-XX-PCB read-only battery temperature supplement. Load after SSDT-BAT0.
// No EC writes, timer or charging policy. VirtualSMC 1.3.8 CBIS bits 16 and 23
// select SMBus temperature only, without publishing an additional SMC sensor key.
DefinitionBlock ("", "SSDT", 2, "FLMH", "BTMPLAB", 0x00000001)
{
    External (_SB_.PC00.LPCB.HWEC, DeviceObj)
    External (_SB_.PC00.LPCB.HWEC.BAT0, DeviceObj)
    External (_SB_.PC00.LPCB.HWEC.ECAV, IntObj)
    External (_SB_.PC00.LPCB.HWEC.ECRB, OpRegionObj)
    External (_SB_.PC00.LPCB.HWEC.EPW8, FieldUnitObj)

    Scope (\_SB.PC00.LPCB.HWEC)
    {
        // OEM ECW1.B0TM is at 0x9C. ECRB starts at 0x80.
        Field (ECRB, ByteAcc, NoLock, Preserve)
        {
            Offset (0x1C),
            BTL8, 8,
            BTH8, 8
        }
    }

    Scope (\_SB.PC00.LPCB.HWEC.BAT0)
    {
        Method (CBIS, 0, Serialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (Package (One) { 0x00810000 })
            }
            Return (Package (One) { Zero })
        }

        Method (CBSS, 0, Serialized)
        {
            // Zero disables the supplement in SMCBatteryManager. Never
            // replace missing data with a fixed, plausible temperature.
            If (!_OSI ("Darwin") || !\_SB.PC00.LPCB.HWEC.ECAV)
            {
                Return (Package (One) { Zero })
            }
            If (!(\_SB.PC00.LPCB.HWEC.EPW8 & 0x02))
            {
                Return (Package (One) { Zero })
            }
            Local0 = \_SB.PC00.LPCB.HWEC.BTH8
            Local1 = \_SB.PC00.LPCB.HWEC.BTL8
            If (Local0 != \_SB.PC00.LPCB.HWEC.BTH8)
            {
                Return (Package (One) { Zero })
            }
            Local2 = ((Local0 << 8) | Local1)
            // Sanity window for decikelvin telemetry only. The board's
            // actual units still require an independent physical check.
            If ((Local2 < 2331) || (Local2 > 3731))
            {
                Return (Package (One) { Zero })
            }
            Local3 = Package (One) { Zero }
            Local3 [Zero] = Local2
            Return (Local3)
        }
    }
}
