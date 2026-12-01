#pragma once

// NPCs placed on top of furniture (original-game bug; Ultima Codex: they "suddenly appear standing on
// top of desks, chairs or chests"). The move-to-destination routine 0x57c9b0 places an actor through
// 0x57cd10 with a step-up limit of its walking step + 50 (and walking step x ring in its stuck
// fallback), so ground up to ~90 units above the destination is accepted: a counter next to the
// destination wins over the floor. [Game] NpcPlacementFix limits those calls to the walking step.
namespace u9r::npc_placement {

void install();  // From DllMain.

}  // namespace u9r::npc_placement
