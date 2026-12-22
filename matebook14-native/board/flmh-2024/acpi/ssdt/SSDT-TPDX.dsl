/*
 * SSDT-TPDX-GPIO.dsl -- Expose Goodix GXTP7863 I2C0 Trackpad as a child of \_SB.PC00.I2C0
 * on macOS ONLY with native Meteor Lake INTC1083 GPIO interrupt (ACPI pin 0x0049 = GPP_C_9).
 *
 * Verified against OEM DSDT (HUAWEI MateBook 14 2024 FLMH-XX-PCB, BIOS 1.22):
 *   - OEM Device (\_SB.PC00.TPD0): _HID="GXTP7863", _CID="PNP0C50", HID2=1, BADR=0x5D, SPED=400kHz.
 *   - OEM TPD0._INI calls INT1 = GNUM(0x00140109):
 *       GCOM=0 (BAR0 +0x00D10000), GGRP=2 (GPP_C, base 0x40), GNMB=9 -> ACPI pin 0x0049 (73) -> hw_pin 38 (GPP_C_9).
 *   - OEM TPD0.SBFG descriptor: Level, ActiveLow, ExclusiveAndWake, PullDefault, "\\_SB.GPI0".
 *
 * Rollback: adding `-vi2c-force-polling` to OpenCore boot-args causes VoodooI2CDeviceNub to
 * skip GpioInt before probing VoodooGPIO and immediately revert to pure polling mode.
 */
DefinitionBlock ("", "SSDT", 2, "FLMH", "TPDXGPIO", 0x00001000)
{
    External (_SB_.PC00.I2C0, DeviceObj)

    Scope (\_SB.PC00.I2C0)
    {
        Device (TPDX)
        {
            Name (_HID, "GXTP7863")
            Name (_CID, "PNP0C50")
            Name (_UID, One)
            Name (_S0W, 0x03)

            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin"))
                {
                    Return (0x0F)
                }

                Return (Zero)
            }

            Method (_CRS, 0, NotSerialized)
            {
                Name (SBFB, ResourceTemplate ()
                {
                    I2cSerialBusV2 (0x005D, ControllerInitiated, 0x00061A80,
                        AddressingMode7Bit, "\\_SB.PC00.I2C0",
                        0x00, ResourceConsumer, , Exclusive,
                        )
                })
                Name (SBFG, ResourceTemplate ()
                {
                    GpioInt (Level, ActiveLow, ExclusiveAndWake, PullDefault, 0x0000,
                        "\\_SB.GPI0", 0x00, ResourceConsumer, ,
                        )
                        {   // Pin list
                            0x0049
                        }
                })
                Return (ConcatenateResTemplate (SBFB, SBFG))
            }

            Method (_DSM, 4, Serialized)
            {
                If ((Arg0 == ToUUID ("3cdff6f7-4267-4555-ad05-b30a3d8938de")))
                {
                    If ((Arg2 == Zero))
                    {
                        If ((Arg1 == One))
                        {
                            Return (Buffer (One)
                            {
                                0x03
                            })
                        }
                    }

                    If ((Arg2 == One))
                    {
                        Return (One)
                    }
                }

                Return (Buffer (One)
                {
                    0x00
                })
            }
        }
    }
}
