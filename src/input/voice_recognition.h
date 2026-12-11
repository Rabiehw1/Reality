// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.
#pragma once

#include <cstdint>

namespace voice_recognition
{
void close();
void clear_words(uint8_t count);
void add_word(uint16_t length, const uint16_t *word, bool japanese);
bool set_mic(bool enabled);
void allow_test_audio(bool allowed);
bool is_speaking(bool pressed);
bool read_match(uint16_t &match);
}
