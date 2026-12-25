/*
 * keys.h - Windows-Tasten als VT200-Tasten.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef KEYS_H
#define KEYS_H

#define KM_KEYPAD 1     /* ESC =    Ziffernblock im Anwendungsmodus */
#define KM_CURSOR 2     /* ESC [?1h Pfeiltasten im Anwendungsmodus */

/* vk, ch, state: aus KEY_EVENT_RECORD, nur gedrueckte Tasten. Schreibt
   hoechstens 8 Zeichen nach out, liefert die Anzahl. */
int key_vt(unsigned vk, unsigned ch, unsigned long state, int modes, char *out);

#endif
