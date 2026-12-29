#include "mpc.h"
#include <stdio.h>
#include <string.h>
static int rd(void*w,int64_t a,void*t,int n){FILE*f=w;fseek(f,a,0);return fread(t,1,n,f);}
int main(int c,char**v){int bad=0;for(int i=1;i<c;i++){FILE*f=fopen(v[i],"rb");fseek(f,0,2);long n=ftell(f);MpcOut o;Mpc*m=mpc_open(rd,f,n,&o);
 if(!m){printf("%s: no\n",v[i]);bad++;continue;}int r;long pic=0,s=0;unsigned h=0;double lead=1e9;while((r=mpc_next(m,&o))>0){if(r==1){pic++;for(int k=0;k<3;k++)for(int y=0;y<o.height>>!!k;y++)for(int x=0;x<o.width>>!!k;x++)h=h*31+o.plane[k][y*o.stride[k]+x];double l=s/44100.-(pic/o.fps);if(pic>3&&l<lead)lead=l;}else s+=o.samples;}
 printf("%s: %d %dx%d pictures %ld (%.2f s) sound %ld (%.2f s) rate %d fps %.3f min lead %.3f hash %08x\n",strrchr(v[i],'/')+1,r,o.width,o.height,pic,pic/o.fps,s,s/44100.,o.rate,o.fps,lead,h);if(r<0)bad++;mpc_close(m);fclose(f);}
 return bad;}
