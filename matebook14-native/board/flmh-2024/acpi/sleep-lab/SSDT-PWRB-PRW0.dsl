// SSDT-PWRB-PRW0.dsl -- FLMH-exact S0 wake GPE (0x6E) for HWEC.PWRB (PNP0C0C)
// Verified against acpi/out/dump/DSDT.aml and live IOACPIPlane:
//   Device path : \_SB.PC00.LPCB.HWEC.PWRB
//   EC _GPE     : 0x6E
// Experimental: for isolated USB EFI testing alongside S0ixStandby.kext (>= 0.6.29).
// Only enable if `-s0ixpwrbtnwake` alone does not wake from Deep Idle.

DefinitionBlock ("", "SSDT", 2, "FLMH", "PWRBPRW0", 0x00001000)
{
    External (_SB_.PC00.LPCB.HWEC.PWRB, DeviceObj)

    Scope (\_SB.PC00.LPCB.HWEC.PWRB)
    {
        Name (PRW0, Package (0x02)
        {
            0x6E,
            0x03
        })
    }
}
