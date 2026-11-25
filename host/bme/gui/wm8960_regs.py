"""Nomi dei registri del WM8960 (datasheet Cirrus/Wolfson, tabella "Register map")."""

NAMES = {
    0x00: "Left input volume", 0x01: "Right input volume", 0x02: "LOUT1 volume (linea/cuffia L)",
    0x03: "ROUT1 volume (linea/cuffia R)", 0x04: "Clocking 1", 0x05: "ADC & DAC control 1",
    0x06: "ADC & DAC control 2", 0x07: "Audio interface 1", 0x08: "Clocking 2", 0x09: "Audio interface 2",
    0x0A: "Left DAC volume", 0x0B: "Right DAC volume", 0x0F: "Reset", 0x10: "3D control",
    0x11: "ALC 1", 0x12: "ALC 2", 0x13: "ALC 3", 0x14: "Noise gate", 0x15: "Left ADC volume",
    0x16: "Right ADC volume", 0x17: "Additional control 1", 0x18: "Additional control 2",
    0x19: "Power management 1", 0x1A: "Power management 2", 0x1B: "Additional control 3",
    0x1C: "Anti-pop 1", 0x1D: "Anti-pop 2", 0x20: "ADCL signal path", 0x21: "ADCR signal path",
    0x22: "Left out mix", 0x25: "Right out mix", 0x26: "Mono out mix 1", 0x27: "Mono out mix 2",
    0x28: "LOUT2 volume (cassa L)", 0x29: "ROUT2 volume (cassa R)", 0x2A: "MONOOUT volume",
    0x2B: "Input boost mixer 1", 0x2C: "Input boost mixer 2", 0x2D: "Bypass 1", 0x2E: "Bypass 2",
    0x2F: "Power management 3", 0x30: "Additional control 4", 0x31: "Class D control 1",
    0x33: "Class D control 3 (guadagni)", 0x34: "PLL N", 0x35: "PLL K 1", 0x36: "PLL K 2", 0x37: "PLL K 3",
}

# Bit con un nome utile per il debug (registro -> {bit: nome})
BITS = {
    0x05: {3: "DACMU muto DAC", 0: "ADCHPD"},
    0x19: {8: "VMIDSEL1", 7: "VMIDSEL0", 6: "VREF", 5: "AINL", 4: "AINR", 3: "ADCL", 2: "ADCR", 1: "MICB", 0: "DIGENB"},
    0x1A: {8: "DACL", 7: "DACR", 6: "LOUT1", 5: "ROUT1", 4: "SPKL", 3: "SPKR", 1: "OUT3", 0: "PLL_EN"},
    0x2F: {5: "LMIC", 4: "RMIC", 3: "LOMIX", 2: "ROMIX"},
    0x31: {7: "SPK_OP_EN R", 6: "SPK_OP_EN L"},
    0x22: {8: "LD2LO", 7: "LI2LO"},
    0x25: {8: "RD2RO", 7: "RI2RO"},
}


def name(reg: int) -> str:
    return NAMES.get(reg, "(riservato)")
