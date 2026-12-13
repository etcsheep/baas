#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void StartMqttRetainMod(HMODULE selfModule);
void StopMqttRetainMod(bool processTerminating);
