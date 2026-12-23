#ifndef MENU_ICON_POLICY_H
#define MENU_ICON_POLICY_H

#include <stdint.h>
#include <stddef.h>
#include <boolean.h>

struct menu_icon_policy
{
   unsigned limit;
   unsigned list_kib;
   unsigned memory_limit;
   unsigned grid_limit;
};

/* A soft target for list artwork, independent of fixed UI textures.
 * The system figures can be process limits on consoles. Never sum
 * them with a GPU heap, which might be backed by that same memory. */
static struct menu_icon_policy menu_icon_policy_for(unsigned choice,
      unsigned short_edge, uint64_t total, uint64_t available,
      unsigned local_mb, bool mipmaps)
{
   struct menu_icon_policy policy;
   unsigned budget;
   if (choice >= 1 && choice <= 3)
   {
      policy.limit = policy.memory_limit = policy.grid_limit = 32u << choice;
      policy.list_kib = 0;
      return policy;
   }
   if ((total && total <= (512ULL << 20))
         || (available && available < (128ULL << 20))
         || (local_mb && local_mb < 128))
      budget = 4;
   else if ((!total && !local_mb) || (total && total <= (2048ULL << 20))
         || (available && available < (512ULL << 20))
         || (local_mb && local_mb < 512))
      budget = 16;
   else if ((total && total <= (4096ULL << 20))
         || (local_mb && local_mb < 1024))
      budget = 48;
   else if (local_mb >= 4096 && total >= (8192ULL << 20))
      budget = 192;
   else
      budget = 96;
   policy.memory_limit = budget == 4 ? 64 : budget == 16 ? 128 : 256;
   policy.grid_limit = policy.limit =
         budget == 4 || (short_edge && short_edge <= 480) ? 64
         : budget == 16 || (short_edge && short_edge <= 900) ? 128 : 256;
   policy.list_kib = budget * (mipmaps ? 768 : 1024);
   return policy;
}

/* Use the driver's final pixel footprint. It already includes its
 * DPI policy, layout constraints and user zoom. Leave 25% headroom
 * for filtering and selection animations. The tile grid is sized
 * independently of menu zoom, so it keeps the display-based limit. */
static void menu_icon_policy_layout(struct menu_icon_policy *policy,
      unsigned pixels)
{
   unsigned target;
   if (!policy->list_kib)
      return;
   target = !pixels ? policy->grid_limit
         : pixels <= 64 * 4 / 5 ? 64 : pixels <= 128 * 4 / 5 ? 128 : 256;
   policy->limit = target < policy->memory_limit ? target : policy->memory_limit;
}

static unsigned menu_icon_policy_limit(const struct menu_icon_policy *policy,
      size_t count)
{
   unsigned side = policy->limit;
   if (policy->list_kib)
      while (side > 64 && count > policy->list_kib / (side * side / 256))
         side /= 2;
   return side;
}
#endif
