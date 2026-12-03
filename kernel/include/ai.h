#pragma once
#include <stdbool.h>

// Mark (ANKA) yapay zeka istemcisi: COM2 üzerinden Mac'teki tools/anka_bridge.py'ye bağlanır.
void ai_init(void);
bool ai_available(void);             // köprü ping'e cevap veriyor mu?
void ai_ask(const char *question);   // cevabı terminale akıtır (Ctrl+C ile iptal)
void ai_reset(void);                 // sohbet geçmişini sıfırla
