/* PDF path coordinates are kept in device pixels, in bottom-up order. */
/* float on the PS2, whose FPU has no doubles: its GCC (R5900, soft doubles)
 * crashes in the register allocator on the functions that take or return
 * points by value */
#ifdef PS2
struct rpdf_point { float x, y; };
#else
struct rpdf_point { double x, y; };
#endif
struct rpdf_edge { struct rpdf_point a, b; int implicit; };
struct rpdf_clip_mask {
   struct rpdf_clip_mask *parent;
   int left,bottom,stride;
   size_t total;
   uint8_t bits[1];
};
struct rpdf_clip { int left,bottom,right,top; struct rpdf_clip_mask *mask; };

static int rpdf_inside_clip(const struct rpdf_clip *clip,int x,int y)
{
   const struct rpdf_clip_mask *m=clip->mask;
   if (!m) return 1;
   x-=m->left;
   return m->bits[(y-m->bottom)*m->stride+x/8] & (1u<<(x&7));
}

static void rpdf_release_clips(struct rpdf_clip_mask **head,struct rpdf_clip_mask *keep)
{
   while (*head!=keep)
   {
      struct rpdf_clip_mask *old=*head;
      *head=old->parent;
      free(old);
   }
}
struct rpdf_path {
   struct rpdf_edge *edges;
   unsigned count,capacity;
   struct rpdf_point start,current;
   int active;
};

static int rpdf_edge_to(struct rpdf_path *path,struct rpdf_point point)
{
   if (!path->active) return 0;
   if (point.x!=path->current.x || point.y!=path->current.y)
   {
      struct rpdf_edge *edge;
      if (path->count==path->capacity)
      {
         unsigned cap=path->capacity ? path->capacity*2 : 32;
         if (cap>65536) return 0;
         edge=(struct rpdf_edge*)realloc(path->edges,cap*sizeof(*edge));
         if (!edge) return 0;
         path->edges=edge; path->capacity=cap;
      }
      edge=path->edges+path->count++;
      edge->a=path->current; edge->b=point; edge->implicit=0;
   }
   path->current=point;
   return 1;
}

static struct rpdf_point rpdf_mid(struct rpdf_point a,struct rpdf_point b)
{
   a.x=(a.x+b.x)*0.5; a.y=(a.y+b.y)*0.5;
   return a;
}

static int rpdf_cubic(struct rpdf_path *path,struct rpdf_point p1,
      struct rpdf_point p2,struct rpdf_point p3,unsigned depth)
{
   struct rpdf_point p0=path->current;
   double error=fabs(3*p1.x-2*p0.x-p3.x)+fabs(3*p1.y-2*p0.y-p3.y)
      +fabs(3*p2.x-p0.x-2*p3.x)+fabs(3*p2.y-p0.y-2*p3.y);
   if (depth>=10 || error<1.5) return rpdf_edge_to(path,p3);
   {
      struct rpdf_point a=rpdf_mid(p0,p1), b=rpdf_mid(p1,p2), c=rpdf_mid(p2,p3);
      struct rpdf_point d=rpdf_mid(a,b), e=rpdf_mid(b,c);
      return rpdf_cubic(path,a,d,rpdf_mid(d,e),depth+1) &&
             rpdf_cubic(path,e,c,p3,depth+1);
   }
}

static uint32_t rpdf_blend(uint32_t bg,uint32_t fg,unsigned alpha,int mode)
{
   unsigned shift,result=0;
   if (alpha==255 && !mode) return fg;
   for (shift=0;shift<=16;shift+=8)
   {
      unsigned a=(bg>>shift)&255,b=(fg>>shift)&255;
      if (mode==1) b=a*b/255;
      else if (mode==2) b=b<128 ? 2*a*b/255 : 255-2*(255-a)*(255-b)/255;
      result|=((a*(255-alpha)+b*alpha+127)/255)<<shift;
   }
   return result;
}

static int rpdf_bound(double value,int lo,int hi)
{
   return value<lo ? lo : value>hi ? hi : (int)value;
}

static void rpdf_path_bounds(const struct rpdf_path *path,struct rpdf_clip *clip)
{
   double l=1e30,r=-1e30,b=1e30,t=-1e30;
   unsigned i;
   for (i=0;i<path->count;i++)
   {
      const struct rpdf_edge *edge=path->edges+i;
      if (edge->a.x<l) l=edge->a.x;
      if (edge->a.x>r) r=edge->a.x;
      if (edge->a.y<b) b=edge->a.y;
      if (edge->a.y>t) t=edge->a.y;
      if (edge->b.x<l) l=edge->b.x;
      if (edge->b.x>r) r=edge->b.x;
      if (edge->b.y<b) b=edge->b.y;
      if (edge->b.y>t) t=edge->b.y;
   }
   clip->left=rpdf_bound(floor(l),clip->left,clip->right);
   clip->right=rpdf_bound(ceil(r),clip->left,clip->right);
   clip->bottom=rpdf_bound(floor(b),clip->bottom,clip->top);
   clip->top=rpdf_bound(ceil(t),clip->bottom,clip->top);
}

static void rpdf_crossings(const struct rpdf_path *path,struct rpdf_clip clip,double scan,int *delta)
{
   unsigned i;
   memset(delta,0,(clip.right-clip.left+1)*sizeof(*delta));
   for (i=0;i<path->count;i++)
   {
      const struct rpdf_edge *edge=path->edges+i;
      if ((edge->a.y>scan)!=(edge->b.y>scan))
      {
         double at=edge->a.x+(scan-edge->a.y)*(edge->b.x-edge->a.x)/(edge->b.y-edge->a.y);
         int k=rpdf_bound(ceil(at-0.5),clip.left,clip.right);
         delta[k-clip.left]+=edge->b.y>edge->a.y ? 1 : -1;
      }
   }
}

static int rpdf_intersect_clip(const struct rpdf_path *path,struct rpdf_clip *clip,
      int even_odd,struct rpdf_clip_mask **head)
{
   struct rpdf_clip_mask *m;
   int x,y,stride,*delta;
   size_t bytes;
   unsigned i;
   int rectangle=path->count==4;
   rpdf_path_bounds(path,clip);
   if (clip->right<=clip->left || clip->top<=clip->bottom) return 1;
   for (i=0;rectangle && i<4;i++)
      if (path->edges[i].a.x!=path->edges[i].b.x && path->edges[i].a.y!=path->edges[i].b.y)
         rectangle=0;
   if (rectangle) return 1;
   stride=(clip->right-clip->left+7)/8;
   bytes=(size_t)stride*(clip->top-clip->bottom)+sizeof(*m);
   if (bytes+(*head ? (*head)->total : 0)>64u*1024*1024) return 0;
   m=(struct rpdf_clip_mask*)calloc(1,bytes);
   delta=(int*)malloc((clip->right-clip->left+1)*sizeof(*delta));
   if (!m || !delta) { free(m); free(delta); return 0; }
   m->parent=*head;
   m->total=bytes+(*head ? (*head)->total : 0);
   m->stride=stride; m->left=clip->left; m->bottom=clip->bottom;
   for (y=clip->bottom;y<clip->top;y++)
   {
      int winding=0;
      uint8_t *row=m->bits+(y-clip->bottom)*stride;
      rpdf_crossings(path,*clip,y+0.5,delta);
      for (x=0;x<clip->right-clip->left;x++)
      {
         winding+=delta[x];
         if ((even_odd ? winding%2 : winding) && rpdf_inside_clip(clip,x+clip->left,y))
            row[x/8]|=1u<<(x&7);
      }
   }
   free(delta);
   clip->mask=*head=m;
   return 1;
}

static int rpdf_fill_path(const struct rpdf_path *path,struct rpdf_clip clip,
      uint32_t *pixels,unsigned width,unsigned height,uint32_t color,
      unsigned alpha,int mode,int even_odd)
{
   int y,x,*delta;
   rpdf_path_bounds(path,&clip);
   if (clip.left>=clip.right || clip.bottom>=clip.top) return 1;
   delta=(int*)malloc((clip.right-clip.left+1)*sizeof(*delta));
   if (!delta) return 0;
   for (y=clip.bottom;y<clip.top;y++)
   {
      double scan=y+0.5;
      int winding=0;
      uint32_t *row=pixels+(height-1-y)*width;
      rpdf_crossings(path,clip,scan,delta);
      for (x=clip.left;x<clip.right;x++)
      {
         winding+=delta[x-clip.left];
         if ((even_odd ? winding%2 : winding) && rpdf_inside_clip(&clip,x,y))
            row[x]=rpdf_blend(row[x],color,alpha,mode);
      }
   }
   free(delta);
   return 1;
}

struct rpdf_radial {
   unsigned count;
   uint8_t samples[256*3];
   double cx,cy,rx,ry;
};

static uint32_t rpdf_radial_color(const struct rpdf_radial *gradient,double x,double y)
{
   double t=rpdf_fmin(1.0,hypot((x-gradient->cx)/gradient->rx,
                           (y-gradient->cy)/gradient->ry))*(gradient->count-1);
   unsigned i=(unsigned)t,j=i+1<gradient->count ? i+1 : i,k,color=0;
   for (k=0;k<3;k++)
      color=(color<<8)|(unsigned)((1-(t-i))*gradient->samples[3*i+k]+
               (t-i)*gradient->samples[3*j+k]+0.5);
   return color;
}

static void rpdf_stroke_path(const struct rpdf_path *path,struct rpdf_clip clip,
      uint32_t *pixels,unsigned width,unsigned height,uint32_t color,
      double thickness,unsigned alpha,int mode,const struct rpdf_radial *gradient)
{
   unsigned i;
   double radius=rpdf_fmax(1.0,thickness)*0.5;
   for (i=0;i<path->count;i++)
   {
      struct rpdf_point a=path->edges[i].a,b=path->edges[i].b;
      double dx=b.x-a.x,dy=b.y-a.y,length=dx*dx+dy*dy;
      int x,y,left=rpdf_bound(floor(rpdf_fmin(a.x,b.x)-radius),clip.left,clip.right);
      int right=rpdf_bound(ceil(rpdf_fmax(a.x,b.x)+radius),clip.left,clip.right);
      int bottom=rpdf_bound(floor(rpdf_fmin(a.y,b.y)-radius),clip.bottom,clip.top);
      int top=rpdf_bound(ceil(rpdf_fmax(a.y,b.y)+radius),clip.bottom,clip.top);
      if (path->edges[i].implicit) continue;
      for (y=bottom;y<top;y++)
         for (x=left;x<right;x++)
         {
            double t=length ? ((x+0.5-a.x)*dx+(y+0.5-a.y)*dy)/length : 0;
            double ex,ey;
            if (t<0) t=0;
            if (t>1) t=1;
            ex=x+0.5-a.x-t*dx; ey=y+0.5-a.y-t*dy;
            if (ex*ex+ey*ey<=radius*radius && rpdf_inside_clip(&clip,x,y))
            {
               uint32_t *pixel=pixels+(height-1-y)*width+x;
               *pixel=rpdf_blend(*pixel,gradient->count ? rpdf_radial_color(gradient,x+0.5,y+0.5) : color,alpha,mode);
            }
         }
   }
}
