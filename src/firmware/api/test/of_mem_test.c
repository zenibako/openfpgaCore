/*
 * of_mem_test.c -- byte-exact check of ../of_mem.c against plain byte loops.
 * Freestanding RV32 program run under qemu-riscv32 (raw Linux syscalls, no
 * libc).  Buffers sit at 0x10400000, inside the cached SDRAM window, so
 * memcpy's cbo.inval line path runs too.  QEMU has no data cache, so the
 * cache-side effect of cbo.inval is only exercised on the RTL harness or
 * device; this test covers results for every alignment pair and length.
 */
typedef unsigned int size_t; typedef unsigned char u8; typedef unsigned int u32;
void *memcpy(void*,const void*,size_t); void *memmove(void*,const void*,size_t);
void *memset(void*,int,size_t); int memcmp(const void*,const void*,size_t);
static long sys(long n,long a,long b,long c,long d,long e,long f){
 register long a0 asm("a0")=a, a1 asm("a1")=b, a2 asm("a2")=c, a3 asm("a3")=d, a4 asm("a4")=e, a5 asm("a5")=f, a7 asm("a7")=n;
 asm volatile("ecall":"+r"(a0):"r"(a1),"r"(a2),"r"(a3),"r"(a4),"r"(a5),"r"(a7):"memory"); return a0;}
static void out(const char*s){size_t n=0;while(s[n])n++;sys(64,1,(long)s,n,0,0,0);}
static void outn(u32 v){char b[12];int i=11;b[i]=0;do{b[--i]='0'+v%10;v/=10;}while(v);out(b+i);}
static void die(const char*w,u32 a,u32 b,u32 n){out("FAIL ");out(w);out(" d=");outn(a);out(" s=");outn(b);out(" n=");outn(n);out("\n");sys(93,1,0,0,0,0,0);}
static u32 seed=1; static u8 rnd(void){seed=seed*1103515245u+12345u;return seed>>16;}
__attribute__((noinline)) static void rcpy(volatile u8*d,const volatile u8*s,size_t n){for(size_t i=0;i<n;i++)d[i]=s[i];}
__attribute__((noinline)) static void rmov(volatile u8*d,const volatile u8*s,size_t n){if(d<s)for(size_t i=0;i<n;i++)d[i]=s[i];else for(size_t i=n;i--;)d[i]=s[i];}
__attribute__((noinline)) static int rcmp(const volatile u8*a,const volatile u8*b,size_t n){for(size_t i=0;i<n;i++)if(a[i]!=b[i])return a[i]-b[i];return 0;}
static int same(volatile u8*a,volatile u8*b,size_t n){for(size_t i=0;i<n;i++)if(a[i]!=b[i])return 0;return 1;}
#define SZ 0x4000
void _start(void){
 /* Buffers inside the cached SDRAM window so the cbo.inval path runs. */
 u8 *base=(u8*)sys(222,0x10400000,6*SZ,3,0x32,-1,0); /* mmap FIXED|ANON|PRIVATE */
 if((u32)base!=0x10400000){out("mmap failed\n");sys(93,2,0,0,0,0,0);}
 u8 *A=base,*B=base+SZ,*C=base+2*SZ,*D=base+3*SZ,*E=base+4*SZ; u32 checks=0;
 static const u32 lens[]={0,1,2,3,4,5,7,8,9,15,16,17,31,32,33,63,64,65,66,67,100,127,128,129,191,192,200,255,256,257,500,1000,1023,1024,1031,2050,4096,4100};
 for(u32 li=0;li<sizeof(lens)/4;li++){u32 n=lens[li];
  for(u32 da=0;da<68;da+=(da<8?1:(da<60?13:1)))for(u32 sa=0;sa<68;sa+=(sa<8?1:(sa<60?13:1))){
   for(u32 i=0;i<SZ;i++){A[i]=rnd();B[i]=rnd();} rcpy(C,B,SZ); rcpy(D,B,SZ);
   /* memcpy */
   void*r=memcpy(C+da+64,A+sa+64,n); rcpy(D+da+64,A+sa+64,n);
   if(r!=C+da+64||!same(C,D,SZ))die("memcpy",da,sa,n);
   checks++;
   /* memset */
   u8 v=rnd(); r=memset(C+da+64,v,n); for(u32 i=0;i<n;i++)D[da+64+i]=v;
   if(r!=C+da+64||!same(C,D,SZ))die("memset",da,sa,n);
   checks++;
   /* memmove overlapping both ways, in one buffer */
   rcpy(C,A,SZ); rcpy(D,A,SZ);
   r=memmove(C+256+da,C+256+sa+((li&1)?0:40),n); rmov(D+256+da,D+256+sa+((li&1)?0:40),n);
   if(r!=C+256+da||!same(C,D,SZ))die("memmove",da,sa,n);
   checks++;
   r=memmove(C+2048+sa+3,C+2048+da,n); rmov(D+2048+sa+3,D+2048+da,n);
   if(!same(C,D,SZ))die("memmove2",da,sa,n);
   checks++;
   /* memcmp: equal, then a difference at each of a few spots */
   rcpy(E+da+64,A+sa+64,n);
   int k=memcmp(E+da+64,A+sa+64,n); if(k!=0)die("memcmp eq",da,sa,n); checks++;
   if(n){u32 spots[4]={0,n/2,n-1,(n*7)/9};for(int j=0;j<4;j++){u32 p=spots[j];u8 o=E[da+64+p];E[da+64+p]=o+1+(rnd()%250);
     int x=memcmp(E+da+64,A+sa+64,n),y=rcmp(E+da+64,A+sa+64,n); if((x<0)!=(y<0)||(x>0)!=(y>0)||x!=y)die("memcmp",da,sa,n);
     x=memcmp(A+sa+64,E+da+64,n); if(x!=-y)die("memcmp rev",da,sa,n); E[da+64+p]=o; checks++;}}
  }}
 out("ok checks=");outn(checks);out("\n");sys(93,0,0,0,0,0,0);
}
