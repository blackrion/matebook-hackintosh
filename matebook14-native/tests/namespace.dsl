DefinitionBlock ("", "DSDT", 2, "FLMH", "TEST", 1) {
 Name (STAS, Zero)
 Scope (\_SB) {
  Device (AC0) { Name (_ADR, Zero) }
  Device (PC00) {
   Name (_ADR, One)
   Device (I2C0) { Name (_ADR, Zero) }
   Device (LPCB) {
    Name (_ADR, One)
    Device (PS2K) { Name (_ADR, Zero) }
    Device (HWEC) {
     Name (_ADR, One)
     Device (BAT0) { Name (_ADR, Zero) }
     Device (LID) { Name (_ADR, One) }
     Device (PWRB) { Name (_ADR, 2) }
    }
   }
  }
 }
}
