DefinitionBlock ("", "SSDT", 2, "FLMH", "PS2VIS", 0x00001000)
{
    External (_SB_.PC00.LPCB.PS2K, DeviceObj)
    External (_SB_.PC00.LPCB.PS2K.XSTA, MethodObj)

    Scope (\_SB.PC00.LPCB.PS2K)
    {
        Method (_STA, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (0x0F)
            }
            Else
            {
                Return (XSTA ())
            }
        }
    }
}
