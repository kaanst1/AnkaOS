#pragma once
#include <stdbool.h>

// Mark (ANKA) yapay zeka istemcisi: önce ağ (HTTP), olmazsa COM2 seri köprüsü (tools/anka_bridge.py).
void ai_init(void);
bool ai_available(void);             // Mark'a ağdan ya da köprüden ulaşılabiliyor mu?
void ai_ask(const char *question);   // cevabı terminale akıtır (Ctrl+C ile iptal)
void ai_reset(void);                 // sohbet geçmişini sıfırla
const char *ai_describe(void);       // "ağ üzerinden (...)" / "seri köprü..." / NULL (ulaşılamıyor)
