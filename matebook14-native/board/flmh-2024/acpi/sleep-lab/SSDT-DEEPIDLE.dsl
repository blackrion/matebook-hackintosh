// SSDT-DEEPIDLE.dsl -- Darwin-only S0ix Deep Idle hooks for FLMH-XX-PCB
// Experimental: for isolated USB EFI testing alongside S0ixStandby.kext (>= 0.6.29).
// Leaves Windows 11 completely untouched (_OSI("Darwin") guard).

DefinitionBlock ("", "SSDT", 2, "FLMH", "DEEPIDLE", 0x00001000)
{
    Scope (\_SB)
    {
        Method (LPS0, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (One)
            }
            Return (Zero)
        }
    }

    Scope (\_GPE)
    {
        Method (LXEN, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (One)
            }
            Return (Zero)
        }
    }
}
