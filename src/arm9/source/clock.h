// Internet clock (clock.c): NTP once per boot in the background, then the RTC.
#pragma once
void clock_start(void);              // starts the background thread (once)
int clock_state(void);               // 0 waiting, 1 synced, 2 failed
void clock_text(char *buf, int n);   // "09:34 Thu Dec 12"
