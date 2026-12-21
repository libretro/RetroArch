#ifndef RETROARCH_INVADER_H
#define RETROARCH_INVADER_H

typedef struct retroarch_icon_point
{
   double x, y;
} retroarch_icon_point_t;

/* RetroArch silhouette in the 64-unit menu icon coordinate system. */
static const retroarch_icon_point_t retroarch_invader_outline[] = {
   {6,34},{8.5,23},{12,23},{10.5,29},{16,29},{17.5,22.5},
   {25,22.5},{22,18},{25.5,18},{29,22.5},{35,22.5},{38.5,18},
   {42,18},{39,22.5},{46.5,22.5},{48,29},{53.5,29},{52,23},
   {55.5,23},{58,34},{49.5,34},{50.5,38.5},{42.5,38.5},
   {48,45.5},{43,45.5},{37.5,38.5},{26.5,38.5},{21,45.5},
   {16,45.5},{21.5,38.5},{13.5,38.5},{14.5,34}
};

#endif
