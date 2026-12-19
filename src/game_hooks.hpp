#pragma once

#include <string>

namespace vicecall::hooks {

void init_paths(void* module_handle);
const std::string& config_path() noexcept;
const std::string& log_path() noexcept;

void log_line(const char* fmt, ...);

bool try_initialize();
bool is_initialized() noexcept;
void shutdown() noexcept;

} // namespace vicecall::hooks
