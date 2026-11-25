// Console su UART0: comandi testuali (modalità monitor) oppure protocollo slcan.
#pragma once

void console_start(void);

// Applica al WM8960 le impostazioni salvate (volume linea, cassa, guadagni, DAC)
void codec_apply_settings(void);
