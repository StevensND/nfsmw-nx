/**
 * @file        system/interfaces/input.h
 * @brief       Abstract input system interface for dependency injection
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <atomic>

#include <rex/hot_data.h>
#include <rex/system/xtypes.h>

namespace rex::system {

class IInputSystem {
 public:
  virtual ~IInputSystem() = default;
  virtual X_STATUS Setup() = 0;
  virtual void Shutdown() = 0;
};

// Port 1694 (host code round, 2026-12-27): the running Runtime's (null before its Setup and after its Shutdown): the game's controller calls
// came to it through the kernel state and the Runtime, two objects of which they need nothing else.
REX_IN_PROGRAM extern std::atomic<IInputSystem*> g_input_system;

}  // namespace rex::system
