/* ITU-T T.6 two-dimensional coding with T.4 horizontal run codes.
 * Each Huffman word is stored with a leading one to retain its length. */
static const uint16_t rpdf_fax_words[2][104] = {
   {
      309, 71, 23, 24, 27, 28, 30, 31, 51, 52,
      39, 40, 72, 67, 116, 117, 106, 107, 167, 140,
      136, 151, 131, 132, 168, 171, 147, 164, 152, 258,
      259, 282, 283, 274, 275, 276, 277, 278, 279, 296,
      297, 298, 299, 300, 301, 260, 261, 266, 267, 338,
      339, 340, 341, 292, 293, 344, 345, 346, 347, 330,
      331, 306, 307, 308, 59, 50, 87, 183, 310, 311,
      356, 357, 360, 359, 716, 717, 722, 723, 724, 725,
      726, 727, 728, 729, 730, 731, 664, 665, 666, 88,
      667, 2056, 2060, 2061, 4114, 4115, 4116, 4117, 4118, 4119,
      4124, 4125, 4126, 4127
   },
   {
      1079, 10, 7, 6, 11, 19, 18, 35, 69, 68,
      132, 133, 135, 260, 263, 536, 1047, 1048, 1032, 2151,
      2152, 2156, 2103, 2088, 2071, 2072, 4298, 4299, 4300, 4301,
      4200, 4201, 4202, 4203, 4306, 4307, 4308, 4309, 4310, 4311,
      4204, 4205, 4314, 4315, 4180, 4181, 4182, 4183, 4196, 4197,
      4178, 4179, 4132, 4151, 4152, 4135, 4136, 4184, 4185, 4139,
      4140, 4186, 4198, 4199, 1039, 4296, 4297, 4187, 4147, 4148,
      4149, 8300, 8301, 8266, 8267, 8268, 8269, 8306, 8307, 8308,
      8309, 8310, 8311, 8274, 8275, 8276, 8277, 8282, 8283, 8292,
      8293, 2056, 2060, 2061, 4114, 4115, 4116, 4117, 4118, 4119,
      4124, 4125, 4126, 4127
   },
};

struct rpdf_fax_bits {
   const uint8_t *next,*end;
   unsigned buffer,count;
};

static int rpdf_fax_peek(struct rpdf_fax_bits *bits,unsigned n)
{
   while (bits->count<n && bits->next<bits->end)
   {
      bits->buffer=(bits->buffer<<8)|*bits->next++;
      bits->count+=8;
   }
   if (bits->count<n) return (bits->buffer<<(n-bits->count))&((1u<<n)-1);
   return (bits->buffer>>(bits->count-n))&((1u<<n)-1);
}

static int rpdf_fax_run(struct rpdf_fax_bits *bits,const uint16_t *table,unsigned *x,unsigned width)
{
   unsigned symbol;
   do {
      unsigned key=rpdf_fax_peek(bits,13);
      unsigned entry=table[key],length=entry>>8,run;
      if (!length || length>bits->count) return 0;
      bits->count-=length;
      symbol=entry&255;
      run=symbol<64 ? symbol : (symbol-63)*64;
      if (run>width-*x) return 0;
      *x+=run;
   } while (symbol>=64);
   return 1;
}

static uint8_t *rpdf_fax_g4(const uint8_t *src,size_t len,unsigned w,unsigned h,int align,int invert)
{
   struct rpdf_fax_bits bits;
   uint16_t *table;
   unsigned *storage,*previous,*current,previous_count=0;
   unsigned y,color,i,stride=(w+7)/8;
   uint8_t *bitmap;
   bits.next=src;
   bits.end=src+len;
   bits.buffer=0;
   bits.count=0;
   if (!w || !h || w>16777216/h) return NULL;
   table=(uint16_t*)calloc(16384,sizeof(*table));
   storage=(unsigned*)malloc(2*((size_t)w+2)*sizeof(*storage));
   bitmap=(uint8_t*)calloc(h,stride);
   if (!table || !storage || !bitmap) goto fail;
   for (color=0;color<2;color++)
      for (i=0;i<104;i++)
      {
         unsigned word=rpdf_fax_words[color][i],n=0,k,start;
         while (word>>(n+1)) n++;
         start=(word-(1u<<n))<<(13-n);
         for (k=0;k<(1u<<(13-n));k++)
            table[color*8192+start+k]=(uint16_t)((n<<8)|i);
      }
   previous=storage; current=storage+w+2;
   for (y=0;y<h;y++)
   {
      unsigned x=0,count=0,steps=0;
      color=0;
      while (x<w)
      {
         unsigned lo=0,hi=previous_count,b1,b2,mode=rpdf_fax_peek(&bits,7);
         unsigned used=1;
         int offset=0;
         while (lo<hi)
         {
            unsigned mid=lo+(hi-lo)/2;
            if (previous[mid]<x || (steps && previous[mid]==x)) lo=mid+1;
            else hi=mid;
         }
         if ((lo&1)!=color) lo++;
         b1=lo<previous_count ? previous[lo] : w;
         b2=lo+1<previous_count ? previous[lo+1] : w;
         if (++steps>2*w+2) goto fail;
         if (mode>=64) {}
         else if (mode>=32) { used=3; offset=mode>=48 ? 1 : -1; }
         else if (mode>=16) used=3;
         else if (mode>=8) used=4;
         else if (mode>=4) { used=6; offset=mode>=6 ? 2 : -2; }
         else if (mode>=2) { used=7; offset=mode==3 ? 3 : -3; }
         else goto fail;
         if (bits.count<used) goto fail;
         bits.count-=used;
         if (mode>=16 && mode<32)
         {
            unsigned k;
            for (k=0;k<2;k++)
            {
               if (count>=w+2 || !rpdf_fax_run(&bits,table+color*8192,&x,w)) goto fail;
               current[count++]=x; color^=1;
            }
         }
         else if (mode>=8 && mode<16)
         { if (b2<=x) goto fail; x=b2; }
         else
         {
            int target=(int)b1+offset;
            if (target<(int)x || target>(int)w || count>=w+2) goto fail;
            current[count++]=x=(unsigned)target;
            color^=1;
         }
      }
      for (i=0;i<count;i+=2)
      {
         unsigned k,stop=i+1<count ? current[i+1] : w;
         for (k=current[i];k<stop;k++)
            bitmap[(size_t)y*stride+k/8]|=128u>>(k%8);
      }
      if (align) bits.count-=bits.count%8;
      { unsigned *tmp=current;current=previous;previous=tmp; }
      previous_count=count;
   }
   if (invert)
   {
      size_t k;
      for (k=0;k<(size_t)stride*h;k++) bitmap[k]^=255;
   }
   free(storage);free(table);return bitmap;
fail:
   free(bitmap);free(storage);free(table);return NULL;
}
