#pragma once

#include "m64p_frontend.h"

namespace game_menu
{
// Called on the emulation thread at a frame boundary.
void poll(ptr_CoreDoCommand command);
}
