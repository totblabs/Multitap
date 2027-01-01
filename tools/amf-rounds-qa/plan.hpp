#pragma once
// What rounds.cpp asks of the made-up AMD runtime (runtime.cpp), and what that one says back: one piece of memory of the program. Its address is in
// the environment (AMF_ROUNDS_PLAN): a runtime that is loaded anew for every encoder keeps nothing itself.
#include <atomic>
enum Fails { failsNot, failsQuery, failsLost, failsSubmit, failsNever, failsInit };
struct Plan {
  // Asked. A time is the longest one; each use takes a random one up to it.
  std::atomic<int> initMs{0}, readMs{0};           // Init, and how long the card's own thread takes before it reads a picture
  std::atomic<int> fails{failsNot}, failsFrom{0};  // from which picture of an encoder on
  std::atomic<int> lateMs{0};                      // the runtime's own thread is not waited for at the encoder's end, and comes back after this time
  std::atomic<int> leaves{0};                      // an object of the runtime stays on the Direct3D device
  // Said.
  std::atomic<long> loads{0}, unloads{0}, opened{0}, closed{0}, submitted{0}, read{0}, heldAtEnd{0}, lost{0}, found{0}, lateCalls{0};
};
