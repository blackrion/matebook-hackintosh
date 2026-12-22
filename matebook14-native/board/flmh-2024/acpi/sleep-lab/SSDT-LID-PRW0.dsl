// SSDT-LID-PRW0.dsl -- FLMH-exact S0 wake GPE (0x6E) for HWEC.LID (PNP0C0D)
// Verified against acpi/out/dump/DSDT.aml and live IOACPIPlane:
//   Device path : \_SB.PC00.LPCB.HWEC.LID
//   EC _GPE     : 0x6E
// Experimental: for isolated USB EFI testing alongside S0ixStandby.kext (>= 0.6.29).
// Uses PRW0 (AppleACPIPlatform S0 wake package) so Windows 11 ignores it.

DefinitionBlock ("", "SSDT", 2, "FLMH", "LIDPRW0", 0x00001000)
{
    External (_SB_.PC00.LPCB.HWEC.LID_, DeviceObj)

    Scope (\_SB.PC00.LPCB.HWEC.LID)
    {
        Name (PRW0, Package (0x02)
        {
            0x6E,
            0x03
        })
    }
}
