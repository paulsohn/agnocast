#include "../src/reservation_policy.hpp"

#include <limits>

using rmw_agnocast::endpoints::ReservationPolicy;

int main()
{
  ReservationPolicy p;
  if (p.automatic_capacity()) return 1;
  p.published(0, false);
  if (p.automatic_capacity()) return 2;
  p.published(4095, false);
  if (p.automatic_capacity() != 4096) return 3;
  p.published(4096, false);
  if (p.automatic_capacity() != 4096) return 4;  // Reuse a close fit.

  ReservationPolicy fresh;
  fresh.published(4096, false);
  auto capacity = fresh.automatic_capacity();
  if (capacity <= 4096 || capacity > 4608) return 5;
  fresh.published(16, true);
  if (fresh.automatic_capacity()) return 6;
  for (int i = 0; i < 2; ++i) {
    fresh.published(16, false);
    if (fresh.automatic_capacity() != capacity) return 7;
  }
  fresh.published(16, false);
  if (fresh.automatic_capacity() != 16) return 8;

  ReservationPolicy limit;
  limit.published(std::numeric_limits<size_t>::max(), false);
  if (limit.automatic_capacity()) return 9;
  limit.published(ReservationPolicy::budget, false);
  if (limit.automatic_capacity() != ReservationPolicy::budget) return 10;
  return 0;
}
