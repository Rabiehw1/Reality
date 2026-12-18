// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// Borrowed for one CoreDoCommand(EXECUTE). All three plugin callbacks run
// synchronously on the emulation thread. Never use this from the SDL mixer.
struct StartupGate
{
	bool active = false;
	void (*beforeSound)() = nullptr;
};

using SetStartupGate = void (*)(StartupGate *);
