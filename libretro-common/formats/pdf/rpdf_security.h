/* Standard PDF security handler, revisions 2 through 4, RC4 streams.
 * Only open documents that authenticate with the empty user password. */
#include <lrc_hash.h>

static void rpdf_rc4(uint8_t *bytes,size_t size,const uint8_t *key,unsigned length)
{
   uint8_t permutation[256];
   unsigned i,j=0;
   size_t n;
   for (i=0;i<256;i++) permutation[i]=(uint8_t)i;
   for (i=0;i<256;i++)
   {
      uint8_t tmp=permutation[i];
      j=(j+tmp+key[i%length])&255;
      permutation[i]=permutation[j]; permutation[j]=tmp;
   }
   for (n=0,i=j=0;n<size;n++)
   {
      uint8_t tmp;
      i=(i+1)&255; tmp=permutation[i];
      j=(j+tmp)&255;
      permutation[i]=permutation[j]; permutation[j]=tmp;
      bytes[n]^=permutation[(permutation[i]+tmp)&255];
   }
}

static int rpdf_key_string(const char *s,const char *end,uint8_t *out,unsigned capacity)
{
   unsigned count=0;
   if (!s || s>=end) return -1;
   if (*s=='<')
   {
      int high=-1;
      while (++s<end && *s!='>')
      {
         int digit;
         if (isspace((unsigned char)*s)) continue;
         if ((digit=rpdf_hex_digit((unsigned char)*s))<0 || count==capacity) return -1;
         if (high<0) high=digit;
         else { out[count++]=(uint8_t)(high*16+digit); high=-1; }
      }
      if (s==end) return -1;
      if (high>=0) out[count++]=(uint8_t)(high*16);
   }
   else if (*s++=='(')
   {
      unsigned depth=1;
      while (s<end)
      {
         unsigned ch=(uint8_t)*s++;
         if (ch=='(') depth++;
         if (ch==')' && !--depth) return (int)count;
         if (ch==92)
         {
            if (s==end) return -1;
            ch=(uint8_t)*s++;
            if (ch==13 || ch==10) { if (ch==13 && s<end && *s==10) s++; continue; }
            if (ch=='n') ch=10;
            else if (ch=='r') ch=13;
            else if (ch=='t') ch=9;
            else if (ch=='b') ch=8;
            else if (ch=='f') ch=12;
            else if (ch>='0' && ch<='7')
            {
               unsigned k;
               ch-='0';
               for (k=0;k<2 && s<end && *s>='0' && *s<='7';k++) ch=ch*8+(*s++-'0');
            }
         }
         if (count==capacity) return -1;
         out[count++]=(uint8_t)ch;
      }
      return -1;
   }
   else return -1;
   return (int)count;
}

static int rpdf_unlock(rpdf_t *p,const char *ref,const char *ids)
{
   static const uint8_t pad[32]={
      0x28,0xbf,0x4e,0x5e,0x4e,0x75,0x8a,0x41,0x64,0x00,0x4e,0x56,0xff,0xfa,0x01,0x08,
      0x2e,0x2e,0x00,0xb6,0xd0,0x68,0x3e,0x80,0x2f,0x0c,0xa9,0xfe,0x64,0x53,0x69,0x7a };
   uint8_t owner[32],user[32],file_id[128],digest[32],little[4];
   const char *dict,*end=p->data+p->size,*s;
   unsigned id,revision,bits=40,permissions,i,k;
   int size,negative;
   MD5_CTX ctx;
   if (!ids || *ids++!='[' || !rpdf_reference(p,&ref,&id) || !(dict=rpdf_object(p,id))) return 0;
   if (!rpdf_match_name(rpdf_bounded_field(dict,"/Filter",end),"/Standard")) return 0;
   s=rpdf_bounded_field(dict,"/R",end);
   if (!s || !rpdf_number(&s,&revision) || revision<2 || revision>4) return 0;
   if (revision==4)
   {
      const char *cf=rpdf_bounded_field(dict,"/CF",end);
      if (!rpdf_match_name(rpdf_bounded_field(dict,"/StmF",end),"/StdCF") ||
          !rpdf_match_name(rpdf_field(rpdf_field(cf,"/StdCF"),"/CFM"),"/V2")) return 0;
   }
   if (revision>2 && (s=rpdf_bounded_field(dict,"/Length",end)) && !rpdf_number(&s,&bits)) return 0;
   if (bits<40 || bits>128 || bits%8) return 0;
   p->key_size=bits/8;
   if (rpdf_key_string(rpdf_bounded_field(dict,"/O",end),end,owner,32)!=32 ||
       rpdf_key_string(rpdf_bounded_field(dict,"/U",end),end,user,32)!=32 ||
       (size=rpdf_key_string(rpdf_dict_space(ids),end,file_id,sizeof(file_id)))<0) return 0;
   if (!(s=rpdf_bounded_field(dict,"/P",end))) return 0;
   negative=*s=='-';
   s+=negative;
   if (!rpdf_number(&s,&permissions)) return 0;
   if (negative) permissions=0u-permissions;
   for (i=0;i<4;i++) little[i]=(uint8_t)(permissions>>(8*i));
   MD5_Init(&ctx); MD5_Update(&ctx,pad,32); MD5_Update(&ctx,owner,32);
   MD5_Update(&ctx,little,4); MD5_Update(&ctx,file_id,size);
   s=rpdf_bounded_field(dict,"/EncryptMetadata",end);
   if (revision==4 && s && !strncmp(s,"false",5))
   { memset(little,255,4); MD5_Update(&ctx,little,4); }
   MD5_Final(p->key,&ctx);
   if (revision>2)
      for (i=0;i<50;i++)
      { MD5_Init(&ctx); MD5_Update(&ctx,p->key,p->key_size); MD5_Final(p->key,&ctx); }
   if (revision==2) memcpy(digest,pad,32);
   else
   { MD5_Init(&ctx); MD5_Update(&ctx,pad,32); MD5_Update(&ctx,file_id,size); MD5_Final(digest,&ctx); }
   for (i=0;i<(revision==2 ? 1u : 20u);i++)
   {
      uint8_t key[16];
      for (k=0;k<p->key_size;k++) key[k]=p->key[k]^i;
      rpdf_rc4(digest,revision==2 ? 32 : 16,key,p->key_size);
   }
   if (memcmp(user,digest,revision==2 ? 32 : 16)) return 0;
   p->decrypted=(uint8_t*)calloc(p->objects,1);
   return p->decrypted!=NULL;
}

static void rpdf_unlock_stream(const rpdf_t *p,unsigned id,char *data,size_t size)
{
   MD5_CTX ctx;
   uint8_t key[16],suffix[5];
   suffix[0]=(uint8_t)id;
   suffix[1]=(uint8_t)(id>>8);
   suffix[2]=(uint8_t)(id>>16);
   suffix[3]=0;
   suffix[4]=0;
   MD5_Init(&ctx); MD5_Update(&ctx,p->key,p->key_size);
   if (p->generation)
   {
      suffix[3]=(uint8_t)p->generation[id];
      suffix[4]=(uint8_t)(p->generation[id]>>8);
   }
   MD5_Update(&ctx,suffix,5); MD5_Final(key,&ctx);
   rpdf_rc4((uint8_t*)data,size,key,p->key_size<11 ? p->key_size+5 : 16);
   p->decrypted[id]=1;
}
