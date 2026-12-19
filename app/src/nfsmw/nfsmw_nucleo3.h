#pragma once

/*
 * THE FOURTH CORE (ARMSX2-NX, issue 12). See nfsmw_nucleo3.cpp.
 *
 * The thread ITSELF calls it, once, when it starts its work. If its role is the one chosen in nfsmw_nucleo3_hilo and
 * the process has core 3, the thread runs on core 3 only from then on. If not, it touches nothing. Returns whether
 * the thread is on core 3.
 */
namespace nfsmw::nucleo3 {
bool QuizaAlNucleo3(const char* papel);
}
