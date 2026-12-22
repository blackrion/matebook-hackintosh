/*
 * SSDT-FTSC-OFF.dsl -- Isolate FocalTech I2C Touchscreen (FTSC1000, \_SB.PC00.TPL1) on macOS ONLY.
 *
 * Verified against OEM DSDT (HUAWEI MateBook 14 2024 FLMH-XX-PCB, BIOS 1.22):
 *   - GNVS SystemMemory field: TPLT (8-bit, 0x0B = FTSC1000 @ I2C 0x38 on 8086:7E79)
 *   - \_SB.PC00.TPL1._STA() returns 0x0F when (TPLT != Zero), else 0x00.
 *
 * Setting TPLT = Zero exclusively under _OSI("Darwin") hides TPL1 cleanly before VoodooI2C
 * probes I2C controllers, preventing boot/shutdown hangs while leaving Windows 11 untouched.
 *
 * Compatibility only. Confirm FTSC1000 isolation before VoodooI2C testing.
 */
DefinitionBlock ("", "SSDT", 2, "FLMH", "FTSCOFF", 0x00000001)
{
    External (TPLT, FieldUnitObj)

    Scope (\)
    {
        If (_OSI ("Darwin"))
        {
            TPLT = Zero
        }
    }
}
