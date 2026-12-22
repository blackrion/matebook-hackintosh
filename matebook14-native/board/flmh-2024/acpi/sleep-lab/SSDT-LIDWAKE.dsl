// SSDT-LIDWAKE.dsl -- FLMH-exact _PRW wake GPE (0x6E) for HWEC.LID (PNP0C0D)
// Verified against acpi/out/dump/DSDT.aml and live IOACPIPlane:
//   Device path : \_SB.PC00.LPCB.HWEC.LID (factory DSDT has NO _PRW)
//   EC _GPE     : 0x6E
// Experimental: for isolated USB EFI testing alongside S0ixStandby.kext (>= 0.6.29).
// AppleACPIPlatform builds the Deep Idle wake GPE set from devices with _PRW;
// PRW0 alone and -s0ixecwake alone are not armed when _PRW is absent.
// Gated on _OSI ("Darwin") so Windows 11 is unaffected.

DefinitionBlock ("", "SSDT", 2, "FLMH", "LIDWAKE", 0x00001000)
{
    External (_SB_.PC00.LPCB.HWEC.LID_, DeviceObj)

    Scope (\_SB.PC00.LPCB.HWEC.LID)
    {
        Method (_PRW, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (Package (0x02)
                {
                    0x6E,
                    0x03
                })
            }

            Return (Package (0x02)
            {
                0x6E,
                Zero
            })
        }
    }
}
