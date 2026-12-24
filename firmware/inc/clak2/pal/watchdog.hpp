#pragma once

#include <concepts>
#include <cstdint>

/// @file watchdog.hpp
/// @brief Portable hardware watchdog driver concept for CLAK2.

namespace clak2::pal {

/// @brief Concept for independent hardware watchdog drivers.
template <typename T>
concept WatchdogDriver = requires(T &wdg, const T &cwdg, uint32_t timeout_ms) {
  { wdg.Start(timeout_ms) } noexcept -> std::same_as<bool>;
  { wdg.Feed() } noexcept -> std::same_as<void>;
  { cwdg.IsStarted() } noexcept -> std::same_as<bool>;
};

} // namespace clak2::pal
