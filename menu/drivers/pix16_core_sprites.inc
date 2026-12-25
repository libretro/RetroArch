/* Original 32-cell sprites for core families without a Dot-Art asset.
 * Internal keys are shared so related cores use one cached sprite. */
struct pix16_sprite_canvas
{
   pix16_t *pix;
   struct pix16_art *art;
   unsigned left, top, right, bottom;
};

static void pix16_sprite_box(struct pix16_sprite_canvas *p, unsigned x, unsigned y,
      unsigned w, unsigned h, uint32_t color)
{
   unsigned i, j;
   uint16_t ink;
   if (!w || !h)
      return;
   if (!p->art)
   {
      if (x < p->left) p->left = x;
      if (y < p->top) p->top = y;
      if (x + w > p->right) p->right = x + w;
      if (y + h > p->bottom) p->bottom = y + h;
      return;
   }
   ink = p->pix->conv(0xff000000u | color);
   x -= p->left;
   y -= p->top;
   for (j = y; j < y + h; j++)
   {
      unsigned at = j * p->art->w + x;
      for (i = 0; i < w; i++)
      {
         p->art->px[at + i] = ink;
         p->art->mask[at + i] = 2;
      }
   }
}

/* Bevel with a one-cell outline and clipped corners. */
static void pix16_sprite_shell(struct pix16_sprite_canvas *p, unsigned x, unsigned y,
      unsigned w, unsigned h, uint32_t face, uint32_t shadow)
{
   pix16_sprite_box(p,x+1,y,w-2,h,0x11111a);
   pix16_sprite_box(p,x,y+1,w,h-2,0x11111a);
   pix16_sprite_box(p,x+1,y+1,w-2,h-2,shadow);
   pix16_sprite_box(p,x+1,y+1,w-3,h-4,face);
   pix16_sprite_box(p,x+2,y+1,w-5,1,0xf5f2ee);
}

static void pix16_core_sprite(const char *name, struct pix16_sprite_canvas *p)
{
   static const uint32_t bars[] = {
      0xf3f1dc, 0xffd642, 0x46d5df, 0x53c654, 0xda5dbb, 0xe94a43, 0x5154cb
   };
   const uint32_t dark = 0x171724, grey = 0x797987, light = 0xd7d8db;
   const uint32_t red = 0xe53e49, gold = 0xffc448, green = 0x69da87;
   unsigned i, j;
#define IS(k) (!strcmp(name, #k))
#define BOX(x,y,w,h,c) pix16_sprite_box(p,x,y,w,h,c)
#define SHELL(x,y,w,h,c,s) pix16_sprite_shell(p,x,y,w,h,c,s)
   if (IS(KEYS) || IS(SAM) || IS(ENTERPRISE) || IS(DICT))
   {
      bool dict = IS(DICT);
      SHELL(1,dict ? 2 : 7,30,dict ? 27 : 18,
            IS(SAM) ? light : 0x565662, IS(SAM) ? grey : 0x2d2e38);
      if (dict)
      {
         BOX(4,5,24,9,dark);
         BOX(5,6,22,7,0xa2bb89);
         BOX(1,15,30,1,dark);
         BOX(7,8,7,1,0x475748);
         BOX(7,10,14,1,0x475748);
      }
      else
      {
         BOX(3,10,9,1,dark);
         for (i = 0; i < 5; i++)
            BOX(17+i*2,9,1,3,IS(SAM) ? bars[i+1] : dark);
      }
      for (j = 0; j < 3; j++)
         for (i = 0; i < (IS(ENTERPRISE) ? 7u : 8u); i++)
         {
            unsigned x = 3 + i*3 + j%2, y = (dict ? 17 : 13) + j*3;
            BOX(x,y,2,2,dark);
            BOX(x,y,2,1,IS(ENTERPRISE) ? 0x42c8cf : IS(SAM) ? grey : light);
         }
      BOX(8,dict ? 26 : 22,12,1,IS(SAM) ? dark : light);
      if (IS(ENTERPRISE))
      {
         BOX(25,15,3,6,dark);
         BOX(24,14,5,4,0xa32236);
         BOX(25,14,3,2,red);
      }
   }
   else if (IS(POCKET) || IS(PHONE) || IS(PAD))
   {
      if (IS(PHONE))
      {
         SHELL(7,1,18,30,0x515884,0x343448);
         BOX(13,4,6,1,dark);
         BOX(9,6,14,12,dark);
         BOX(10,7,12,10,0x75b9cf);
         BOX(11,8,8,1,0xb7e9ef);
         BOX(10,19,3,2,green);
         BOX(19,19,3,2,red);
         BOX(14,18,4,4,light);
         for (i = 0; i < 9; i++)
            BOX(10+i%3*4,23+i/3*2,3,1,light);
      }
      else
      {
         SHELL(1,8,30,16,light,grey);
         if (IS(POCKET))
         {
            BOX(9,10,14,12,dark);
            BOX(10,11,12,10,0x789baf);
            BOX(11,12,7,1,0xc3e6ee);
         }
         else
         {
            SHELL(2,17,7,9,light,grey);
            SHELL(23,17,7,9,light,grey);
            BOX(12,17,3,1,dark);
            BOX(17,17,3,1,dark);
         }
         BOX(3,14,5,2,dark);
         BOX(5,12,1,6,dark);
         BOX(24,15,2,2,red);
         BOX(27,13,2,2,0x4959b0);
      }
   }
   else if (IS(CART) || IS(MULTI) || IS(ROM))
   {
      if (IS(MULTI))
      {
         SHELL(9,1,21,24,0xdc5655,0x932e46);
         SHELL(5,4,21,24,0x62bd90,0x377566);
      }
      SHELL(2,7,22,24,IS(ROM) ? light : 0x6977be,0x3c4264);
      BOX(5,11,16,12,dark);
      BOX(6,12,14,10,IS(ROM) ? 0xa2c8ce : 0x334079);
      for (i = 0; i < 4; i++)
      {
         BOX(7+i,16-i,2,2,gold);
         BOX(7+i,16+i,2,2,gold);
         BOX(17-i,16-i,2,2,green);
         BOX(17-i,16+i,2,2,green);
      }
      BOX(5,26,16,4,dark);
      for (i = 0; i < 7; i++)
         BOX(6+i*2,27,1,3,gold);
   }
   else if (IS(AUDIO) || IS(DISC) || IS(TARGET))
   {
      bool aim = IS(TARGET), audio = IS(AUDIO);
      if (audio || IS(DISC))
         SHELL(4,2,24,28,audio ? 0x42404c : 0xbfc6d7,grey);
      for (i = 0; i < 27; i++)
         for (j = 0; j < 27; j++)
         {
            int dx = (int)i-13, dy = (int)j-13;
            int r = dx*dx + dy*dy;
            if (aim && r <= 166)
               BOX(i+3,j+3,1,1,r > 134 ? dark : r > 94 ? red : r > 72 ? dark : r < 8 ? gold : 0x303047);
            else if (!aim && r <= 100)
               BOX(i+3,j+3,1,1,r > 81 || r < 10 ? dark : r < 21 ? light :
                     audio ? (r < 58 ? 0x50505c : grey) :
                     (dx*dy < 0 ? 0x9be1df : 0xf6e2fc));
         }
      if (aim)
         for (i = 0; i < 2; i++)
         {
            BOX(15,1+i*21,3,10,dark);
            BOX(1+i*21,15,10,3,dark);
            BOX(16,2+i*21,1,8,gold);
            BOX(2+i*21,16,8,1,gold);
         }
      else
      {
         BOX(7,26,4,1,green);
         BOX(21,26,3,1,red);
      }
   }
   else if (IS(CPU) || IS(GPU))
   {
      for (i = 0; i < 7; i++)
      {
         BOX(6+i*3,2,2,28,grey);
         BOX(2,6+i*3,28,2,grey);
      }
      SHELL(5,5,22,22,0x434455,dark);
      BOX(9,9,14,14,dark);
      BOX(10,10,12,12,IS(GPU) ? 0x417cb3 : 0x358675);
      for (i = 0; i < 3; i++)
         BOX(12+3*i,12,2,8,IS(GPU) ? bars[i+1] : green);
      BOX(7,22,1,1,gold);
   }
   else if (IS(BOOK))
   {
      SHELL(1,6,30,21,0x9b5438,0x683328);
      for (i = 0; i < 2; i++)
      {
         BOX(3+i*13,5,12,18,0xffe6b7);
         BOX(4+i*13,5,10,1,0xfff9dc);
         for (j = 0; j < 5; j++)
            BOX(5+i*13,9+j*2,j == 4 ? 5 : 8,1,0x996547);
      }
      BOX(19,5,3,7,red);
   }
   else
   {
      SHELL(1,4,30,22,light,grey);
      BOX(4,7,24,15,dark);
      BOX(24,23,3,1,green);
      BOX(11,26,10,2,dark);
      BOX(7,28,18,2,grey);
      if (IS(BARS))
         for (i = 0; i < 7; i++)
            BOX(5+3*i,8,3,11,bars[i]);
      else if (IS(PONG))
      {
         BOX(7,10,2,6,light);
         BOX(23,14,2,6,light);
         BOX(12,13,2,2,gold);
         for (i = 0; i < 6; i++)
            BOX(16,9+2*i,1,1,grey);
      }
      else if (IS(SHIP))
      {
         for (i = 0; i < 7; i++)
            BOX(15-i,9+i,2+i*2,2,i < 5 ? light : red);
         BOX(15,12,2,4,0x449bea);
         BOX(14,17,4,2,gold);
      }
      else if (IS(PUZZLE))
      {
         for (i = 0; i < 14; i++)
            BOX(6+4*(i%5),9+4*(i/5),3,3,bars[i%7]);
      }
      else if (IS(NET))
      {
         for (i = 0; i < 2; i++)
         {
            BOX(8+3*i,9+4*i,16-6*i,2,green);
            BOX(6+3*i,11+4*i,2,2,green);
            BOX(24-3*i,11+4*i,2,2,green);
         }
         BOX(14,17,4,3,green);
      }
      else
      {
         for (i = 0; i < 5; i++)
         {
            BOX(8+i,10+i,2,2,green);
            BOX(8+i,18-i,2,2,green);
         }
         BOX(16,18,7,2,light);
      }
   }
#undef SHELL
#undef BOX
#undef IS
}
