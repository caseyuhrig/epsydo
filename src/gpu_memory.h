#pragma once

namespace filament {
class Engine;
}

// Windows gives each app a share of the graphics card's memory, and the share shrinks when other apps need more. Past
// it, some drivers refuse even tiny textures, and Filament then ends the app.
//
// After this call, a texture the card has no room for goes in normal memory, which the card can also draw from, only
// slower. Call it once, right after creating the engine.
void useNormalMemoryWhenGpuIsFull(filament::Engine& engine);
