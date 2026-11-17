#pragma once

namespace u9r::actor_check {

// [Debug] ActorCheck = seconds (0 = off): walks the 512 actor records and logs actors in states that
// precede known crashes (no world object, active object without its cell record, cell not loaded).
// Called once per frame; scans every ActorCheck seconds.
void frame();

}  // namespace u9r::actor_check
