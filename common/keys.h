/*
 * keys.h - Windows-Tasten als VT200-Tasten.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef KEYS_H
#define KEYS_H

#define KM_KEYPAD 1     /* ESC =    Ziffernblock im Anwendungsmodus */
#define KM_CURSOR 2     /* ESC [?1h Pfeiltasten im Anwendungsmodus */
#define KM_VT52   4     /* Folgen des VT52 */
#define KM_VT100  8     /* nur die Tasten des VT100 */

/* vk, ch, state: aus KEY_EVENT_RECORD, nur gedrueckte Tasten. Schreibt
   hoechstens 8 Zeichen nach out, liefert die Anzahl. */
int key_vt(unsigned vk, unsigned ch, unsigned long state, int modes, char *out);

#endif
