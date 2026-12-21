#ifndef MENU_ICON_SIZE_H
#define MENU_ICON_SIZE_H

/* For setup code measured to grow under speed optimization. GCC 12
 * added -Oz. Keep attribute probes away from old preprocessors and
 * leave unoptimized and size-optimized builds at their chosen level.
 * Switching to -Os for ozone_icon_gear crashes the PSL1GHT PPU
 * compiler in rs6000_savres_routine_name. Keep the target flags. */
#if defined(__GNUC__) && !defined(__clang__) && defined(__has_attribute) \
      && !defined(__PSL1GHT__) && defined(__OPTIMIZE__) && !defined(__OPTIMIZE_SIZE__)
#if __has_attribute(__optimize__)
#if __GNUC__ >= 12
#define MENU_ICON_GCC_SIZE __attribute__((__optimize__("Oz")))
#else
#define MENU_ICON_GCC_SIZE __attribute__((__optimize__("Os")))
#endif
#endif
#endif
#ifndef MENU_ICON_GCC_SIZE
#define MENU_ICON_GCC_SIZE
#endif

#endif
