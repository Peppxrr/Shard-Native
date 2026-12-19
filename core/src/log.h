// Diagnostic log on stderr (stdout carries only the PORT handshake).
//
// Every caller only formats and enqueues; a dedicated writer thread drains a
// bounded queue so a slow or stalled reader of the stderr pipe can never block
// capture, encoding or the RPC event loop. When the queue is full, lines are
// dropped and the drop count is reported.
#pragma once

#include <cstdarg>
#include <string>

namespace shard {

void logStart();
// Drains queued lines and joins the writer. Safe to call more than once.
void logStop();
void logLine(std::string line);
// printf-style; distinct from <cmath>'s logf.
void logFormat(const char* format, ...);

} // namespace shard
